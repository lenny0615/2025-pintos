#include "vm/page.h"
#include <string.h>
#include <stdio.h>
#include "threads/thread.h"
#include "threads/malloc.h"
#include "threads/palloc.h"
#include "threads/vaddr.h"
#include "userprog/pagedir.h"
#include "vm/frame.h"
#include "vm/swap.h"
#include "filesys/file.h"

static unsigned page_hash_func(const struct hash_elem *e, void *aux);
static bool page_less_func(const struct hash_elem *a, 
                           const struct hash_elem *b, void *aux);
static void page_destroy_func(struct hash_elem *e, void *aux);

void
sup_page_table_init(struct hash *spt)
{
    hash_init(spt, page_hash_func, page_less_func, NULL);
}

void
sup_page_table_destroy(struct hash *spt)
{
    hash_destroy(spt, page_destroy_func);
}

bool
sup_page_table_insert_file(struct hash *spt, void *upage,
                            struct file *file, off_t offset,
                            uint32_t read_bytes, uint32_t zero_bytes,
                            bool writable)
{
    struct sup_page_table_entry *spte = malloc(sizeof(struct sup_page_table_entry));
    if (spte == NULL)
        return false;
    
    spte->upage = upage;
    spte->type = PAGE_FILE;
    spte->writable = writable;
    spte->loaded = false;
    
    spte->file = file;
    spte->file_offset = offset;
    spte->read_bytes = read_bytes;
    spte->zero_bytes = zero_bytes;
    
    spte->swap_slot = 0;
    spte->mapid = -1;
    
    struct hash_elem *result = hash_insert(spt, &spte->elem);
    if (result != NULL) {
        free(spte);
        return false;
    }
    
    return true;
}

bool
sup_page_table_insert_zero(struct hash *spt, void *upage, bool writable)
{
    struct sup_page_table_entry *spte = malloc(sizeof(struct sup_page_table_entry));
    if (spte == NULL)
        return false;
    
    spte->upage = upage;
    spte->type = PAGE_ZERO;
    spte->writable = writable;
    spte->loaded = false;
    
    spte->file = NULL;
    spte->file_offset = 0;
    spte->read_bytes = 0;
    spte->zero_bytes = PGSIZE;
    
    spte->swap_slot = 0;
    spte->mapid = -1;
    
    struct hash_elem *result = hash_insert(spt, &spte->elem);
    if (result != NULL) {
        free(spte);
        return false;
    }
    
    return true;
}

bool
sup_page_table_insert_mmap(struct hash *spt, void *upage,
                            struct file *file, off_t offset,
                            uint32_t read_bytes, uint32_t zero_bytes,
                            int mapid)
{
    struct sup_page_table_entry *spte = malloc(sizeof(struct sup_page_table_entry));
    if (spte == NULL)
        return false;
    
    spte->upage = upage;
    spte->type = PAGE_MMAP;
    spte->writable = true;
    spte->loaded = false;
    
    spte->file = file;
    spte->file_offset = offset;
    spte->read_bytes = read_bytes;
    spte->zero_bytes = zero_bytes;
    
    spte->swap_slot = 0;
    spte->mapid = mapid;
    
    struct hash_elem *result = hash_insert(spt, &spte->elem);
    if (result != NULL) {
        free(spte);
        return false;
    }
    
    return true;
}

struct sup_page_table_entry *
sup_page_table_lookup(struct hash *spt, void *upage)
{
    struct sup_page_table_entry spte;
    struct hash_elem *e;
    
    spte.upage = upage;
    e = hash_find(spt, &spte.elem);
    
    return e != NULL ? hash_entry(e, struct sup_page_table_entry, elem) : NULL;
}

void
sup_page_table_remove(struct hash *spt, struct sup_page_table_entry *spte)
{
    hash_delete(spt, &spte->elem);
    free(spte);
}

bool
load_page(struct sup_page_table_entry *spte)
{
    if (spte->loaded)
        return true;
    
    /* If page was swapped out, load from swap regardless of original type */
    if (spte->swap_slot != 0 || spte->type == PAGE_SWAP) {
        return load_page_from_swap(spte);
    }
    
    switch (spte->type) {
        case PAGE_FILE:
        case PAGE_MMAP:
            return load_page_from_file(spte);
        case PAGE_ZERO:
            return load_page_from_file(spte);
        default:
            return false;
    }
}

bool
load_page_from_file(struct sup_page_table_entry *spte)
{
    void *kpage = frame_alloc(PAL_USER, spte->upage);
    if (kpage == NULL)
        return false;
    
    if (spte->read_bytes > 0) {
        file_seek(spte->file, spte->file_offset);
        if (file_read(spte->file, kpage, spte->read_bytes) != (int)spte->read_bytes) {
            frame_free(kpage);
            return false;
        }
    }
    
    memset(kpage + spte->read_bytes, 0, spte->zero_bytes);
    
    struct thread *cur = thread_current();
    if (!pagedir_set_page(cur->pagedir, spte->upage, kpage, spte->writable)) {
        frame_free(kpage);
        return false;
    }
    
    spte->loaded = true;
    return true;
}

bool
load_page_from_swap(struct sup_page_table_entry *spte)
{
    void *kpage = frame_alloc(PAL_USER, spte->upage);
    if (kpage == NULL)
        return false;
    
    swap_in(spte->swap_slot, kpage);
    spte->swap_slot = 0;  /* Clear swap slot after loading */
    
    struct thread *cur = thread_current();
    if (!pagedir_set_page(cur->pagedir, spte->upage, kpage, spte->writable)) {
        frame_free(kpage);
        return false;
    }
    
    spte->loaded = true;
    /* Keep original type (PAGE_MMAP stays PAGE_MMAP, etc.) 
       Only change PAGE_SWAP back to PAGE_ZERO */
    if (spte->type == PAGE_SWAP) {
        spte->type = PAGE_ZERO;
    }
    
    return true;
}

bool
grow_stack(void *upage)
{
    struct thread *cur = thread_current();
    
    if (!sup_page_table_insert_zero(&cur->sup_page_table, upage, true))
        return false;
    
    struct sup_page_table_entry *spte = sup_page_table_lookup(&cur->sup_page_table, upage);
    if (spte == NULL)
        return false;
    
    return load_page(spte);
}

static unsigned
page_hash_func(const struct hash_elem *e, void *aux UNUSED)
{
    const struct sup_page_table_entry *spte = hash_entry(e, struct sup_page_table_entry, elem);
    return hash_bytes(&spte->upage, sizeof(spte->upage));
}

static bool
page_less_func(const struct hash_elem *a, const struct hash_elem *b, void *aux UNUSED)
{
    const struct sup_page_table_entry *spte_a = hash_entry(a, struct sup_page_table_entry, elem);
    const struct sup_page_table_entry *spte_b = hash_entry(b, struct sup_page_table_entry, elem);
    
    return spte_a->upage < spte_b->upage;
}

static void
page_destroy_func(struct hash_elem *e, void *aux UNUSED)
{
    struct sup_page_table_entry *spte = hash_entry(e, struct sup_page_table_entry, elem);
    
    if (spte->type == PAGE_SWAP) {
        swap_free(spte->swap_slot);
    }
    
    /* Note: frame은 process_exit()에서 이미 해제됨 */
    
    free(spte);
}