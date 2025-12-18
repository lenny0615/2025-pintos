#include "vm/swap.h"
#include <stdio.h>
#include <bitmap.h>
#include "threads/vaddr.h"
#include "threads/synch.h"
#include "devices/block.h"

#define SECTORS_PER_PAGE (PGSIZE / BLOCK_SECTOR_SIZE)

static struct swap_table st;
static struct lock swap_lock;

void
swap_table_init(void)
{
    st.swap_block = block_get_role(BLOCK_SWAP);
    
    if (st.swap_block == NULL) {
        printf("Warning: No swap device found. Swap functionality disabled.\n");
        st.swap_size = 0;
        st.swap_map = NULL;
        return;
    }
    
    st.swap_size = block_size(st.swap_block) / SECTORS_PER_PAGE;
    st.swap_map = bitmap_create(st.swap_size);
    
    if (st.swap_map == NULL) {
        printf("Failed to create swap bitmap\n");
        PANIC("swap_table_init: bitmap_create failed");
    }
    
    bitmap_set_all(st.swap_map, false);
    lock_init(&swap_lock);
    
    printf("Swap: initialized with %zu slots (%zu KB)\n", 
           st.swap_size, st.swap_size * 4);
}

size_t
swap_out(void *kpage)
{
    /* If no swap device, return error instead of panic */
    if (st.swap_block == NULL)
        return BITMAP_ERROR;
    
    lock_acquire(&swap_lock);
    
    size_t slot_idx = bitmap_scan_and_flip(st.swap_map, 0, 1, false);
    
    if (slot_idx == BITMAP_ERROR) {
        lock_release(&swap_lock);
        return BITMAP_ERROR;
    }
    
    block_sector_t sector = slot_idx * SECTORS_PER_PAGE;
    
    for (int i = 0; i < SECTORS_PER_PAGE; i++) {
        block_write(st.swap_block, sector + i, 
                   (uint8_t *)kpage + i * BLOCK_SECTOR_SIZE);
    }
    
    lock_release(&swap_lock);
    
    return slot_idx;
}

void
swap_in(size_t slot_idx, void *kpage)
{
    if (st.swap_block == NULL)
        PANIC("swap_in: no swap device");
    
    lock_acquire(&swap_lock);
    
    if (!bitmap_test(st.swap_map, slot_idx)) {
        lock_release(&swap_lock);
        PANIC("swap_in: slot %zu is not in use", slot_idx);
    }
    
    block_sector_t sector = slot_idx * SECTORS_PER_PAGE;
    
    for (int i = 0; i < SECTORS_PER_PAGE; i++) {
        block_read(st.swap_block, sector + i,
                  (uint8_t *)kpage + i * BLOCK_SECTOR_SIZE);
    }
    
    bitmap_set(st.swap_map, slot_idx, false);
    
    lock_release(&swap_lock);
}

void
swap_free(size_t slot_idx)
{
    if (st.swap_block == NULL)
        return;
    
    lock_acquire(&swap_lock);
    
    if (!bitmap_test(st.swap_map, slot_idx)) {
        lock_release(&swap_lock);
        PANIC("swap_free: slot %zu is not in use", slot_idx);
    }
    
    bitmap_set(st.swap_map, slot_idx, false);
    
    lock_release(&swap_lock);
}