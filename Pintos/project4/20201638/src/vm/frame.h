#ifndef VM_FRAME_H
#define VM_FRAME_H

#include <list.h>
#include "threads/palloc.h"
#include "threads/synch.h"

/* Frame Table Entry (FTE) */
struct frame_table_entry
{
    void *kpage;                    /* Kernel virtual address (physical frame) */
    void *upage;                    /* User virtual address mapped to this frame */
    struct thread *owner;           /* Thread that owns this frame */
    
    bool pinned;                    /* True if frame should not be evicted */
    
    struct list_elem elem;          /* List element for frame table */
};

/* Frame Table */
struct frame_table
{
    struct list frame_list;         /* List of all frames */
    struct list_elem *clock_hand;   /* Clock hand for second chance algorithm */
    struct lock frame_lock;         /* Lock for frame table access */
};

/* Frame Table initialization */
void frame_table_init(void);

/* Frame allocation */
void *frame_alloc(enum palloc_flags flags, void *upage);

/* Frame deallocation (removes entry and frees page) */
void frame_free(void *kpage);

/* Remove frame table entry only (don't free page) 
   Used during process_exit when pagedir_destroy will free pages */
void frame_remove_entry(void *kpage);

/* Frame Table Entry lookup */
struct frame_table_entry *frame_lookup(void *kpage);

/* Page Replacement - Second Chance Algorithm */
void *frame_evict(void);

/* Frame pin/unpin (prevent eviction) */
void frame_pin(void *kpage);
void frame_unpin(void *kpage);

#endif /* vm/frame.h */