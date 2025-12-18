#include "vm/frame.h"
#include <stdio.h>
#include <string.h>
#include <bitmap.h>
#include "threads/thread.h"
#include "threads/malloc.h"
#include "threads/palloc.h"
#include "threads/vaddr.h"
#include "userprog/pagedir.h"
#include "vm/page.h"
#include "vm/swap.h"

/* Global Frame Table */
static struct frame_table ft;

/* Frame Table initialization */
void
frame_table_init(void)
{
    list_init(&ft.frame_list);
    ft.clock_hand = NULL;
    lock_init(&ft.frame_lock);
}

/* Frame allocation */
void *
frame_alloc(enum palloc_flags flags, void *upage)
{
    ASSERT(flags & PAL_USER);
    
    lock_acquire(&ft.frame_lock);
    
    void *kpage = palloc_get_page(flags);
    
    if (kpage == NULL) {
        /* frame_evict releases the lock before I/O operations */
        kpage = frame_evict();
        if (kpage == NULL) {
            /* Lock was released by frame_evict, nothing to release */
            return NULL;
        }
        /* frame_evict released the lock, re-acquire it */
        lock_acquire(&ft.frame_lock);
    }
    
    struct frame_table_entry *fte = malloc(sizeof(struct frame_table_entry));
    if (fte == NULL) {
        palloc_free_page(kpage);
        lock_release(&ft.frame_lock);
        return NULL;
    }
    
    fte->kpage = kpage;
    fte->upage = upage;
    fte->owner = thread_current();
    fte->pinned = false;
    
    list_push_back(&ft.frame_list, &fte->elem);
    
    if (ft.clock_hand == NULL)
        ft.clock_hand = list_begin(&ft.frame_list);
    
    lock_release(&ft.frame_lock);
    return kpage;
}

/* Frame deallocation - removes from frame table and frees physical page */
void
frame_free(void *kpage)
{
    lock_acquire(&ft.frame_lock);
    
    struct list_elem *e;
    struct frame_table_entry *fte = NULL;
    
    for (e = list_begin(&ft.frame_list); e != list_end(&ft.frame_list);
         e = list_next(e)) {
        struct frame_table_entry *f = list_entry(e, struct frame_table_entry, elem);
        if (f->kpage == kpage) {
            fte = f;
            break;
        }
    }
    
    if (fte != NULL) {
        if (ft.clock_hand == &fte->elem) {
            ft.clock_hand = list_next(ft.clock_hand);
            if (ft.clock_hand == list_end(&ft.frame_list))
                ft.clock_hand = list_begin(&ft.frame_list);
        }
        
        list_remove(&fte->elem);
        free(fte);
        
        /* Only free the page if it was in the frame table */
        palloc_free_page(kpage);
    }
    /* If not in frame table, don't call palloc_free_page - 
       the page will be freed by pagedir_destroy() */
    
    lock_release(&ft.frame_lock);
}

/* Remove frame table entry only (don't free physical page) 
   Used during process_exit when pagedir_destroy will free pages */
void
frame_remove_entry(void *kpage)
{
    lock_acquire(&ft.frame_lock);
    
    struct list_elem *e;
    struct frame_table_entry *fte = NULL;
    
    for (e = list_begin(&ft.frame_list); e != list_end(&ft.frame_list);
         e = list_next(e)) {
        struct frame_table_entry *f = list_entry(e, struct frame_table_entry, elem);
        if (f->kpage == kpage) {
            fte = f;
            break;
        }
    }
    
    if (fte != NULL) {
        if (ft.clock_hand == &fte->elem) {
            ft.clock_hand = list_next(ft.clock_hand);
            if (ft.clock_hand == list_end(&ft.frame_list))
                ft.clock_hand = list_begin(&ft.frame_list);
        }
        
        list_remove(&fte->elem);
        free(fte);
    }
    
    lock_release(&ft.frame_lock);
}

/* Frame Table Entry lookup */
struct frame_table_entry *
frame_lookup(void *kpage)
{
    struct list_elem *e;
    
    for (e = list_begin(&ft.frame_list); e != list_end(&ft.frame_list);
         e = list_next(e)) {
        struct frame_table_entry *fte = list_entry(e, struct frame_table_entry, elem);
        if (fte->kpage == kpage)
            return fte;
    }
    
    return NULL;
}

/* Second Chance (Clock) Algorithm for Page Replacement */
void *
frame_evict(void)
{
    if (list_empty(&ft.frame_list))
        return NULL;
    
    struct frame_table_entry *victim = NULL;
    size_t iterations = 0;
    size_t frame_count = list_size(&ft.frame_list);
    
    while (iterations < frame_count * 2) {
        if (ft.clock_hand == NULL || ft.clock_hand == list_end(&ft.frame_list))
            ft.clock_hand = list_begin(&ft.frame_list);
        
        struct frame_table_entry *fte = list_entry(ft.clock_hand, 
                                                    struct frame_table_entry, elem);
        
        if (fte->pinned) {
            ft.clock_hand = list_next(ft.clock_hand);
            iterations++;
            continue;
        }
        
        struct thread *owner = fte->owner;
        if (owner == NULL || owner->pagedir == NULL) {
            ft.clock_hand = list_next(ft.clock_hand);
            iterations++;
            continue;
        }
        
        bool accessed = pagedir_is_accessed(owner->pagedir, fte->upage);
        
        if (accessed) {
            pagedir_set_accessed(owner->pagedir, fte->upage, false);
            ft.clock_hand = list_next(ft.clock_hand);
            iterations++;
        } else {
            victim = fte;
            break;
        }
    }
    
    if (victim == NULL)
        return NULL;
    
    struct thread *owner = victim->owner;
    void *upage = victim->upage;
    void *kpage = victim->kpage;
    
    /* Get dirty bit BEFORE clearing the page */
    bool dirty = pagedir_is_dirty(owner->pagedir, upage);
    
    /* Get SPTE while still holding lock */
    struct sup_page_table_entry *spte = sup_page_table_lookup(&owner->sup_page_table, upage);
    
    /* Remove from frame table */
    ft.clock_hand = list_next(ft.clock_hand);
    if (ft.clock_hand == list_end(&ft.frame_list))
        ft.clock_hand = list_begin(&ft.frame_list);
    
    list_remove(&victim->elem);
    free(victim);
    
    /* Clear page table entry */
    pagedir_clear_page(owner->pagedir, upage);
    
    /* Release lock before I/O operations to prevent deadlock */
    lock_release(&ft.frame_lock);
    
    if (spte != NULL) {
        /* All pages go to swap to avoid filesys_lock deadlock.
           MMAP pages will be written back to file on munmap. */
        size_t slot = swap_out(kpage);
        if (slot == BITMAP_ERROR) {
            /* Swap failed - free the page */
            palloc_free_page(kpage);
            return NULL;
        }
        spte->swap_slot = slot;
        if (spte->type != PAGE_MMAP) {
            spte->type = PAGE_SWAP;
        }
        /* For MMAP, keep type as PAGE_MMAP but mark as swapped */
        
        spte->loaded = false;
    }
    
    /* NOTE: Lock is NOT re-acquired here.
       The caller (frame_alloc) must re-acquire if needed. */
    
    return kpage;
}

void
frame_pin(void *kpage)
{
    lock_acquire(&ft.frame_lock);
    struct frame_table_entry *fte = frame_lookup(kpage);
    if (fte != NULL)
        fte->pinned = true;
    lock_release(&ft.frame_lock);
}

void
frame_unpin(void *kpage)
{
    lock_acquire(&ft.frame_lock);
    struct frame_table_entry *fte = frame_lookup(kpage);
    if (fte != NULL)
        fte->pinned = false;
    lock_release(&ft.frame_lock);
}