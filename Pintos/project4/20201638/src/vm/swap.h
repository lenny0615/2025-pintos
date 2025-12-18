#ifndef VM_SWAP_H
#define VM_SWAP_H

#include <bitmap.h>
#include "devices/block.h"

/* Swap Table */
struct swap_table
{
    struct block *swap_block;       /* Swap block device */
    struct bitmap *swap_map;        /* Bitmap for tracking free/used slots */
    size_t swap_size;               /* Total number of swap slots */
};

/* Swap Table 초기화 */
void swap_table_init(void);

/* Page를 Swap disk에 쓰기 (swap out) */
size_t swap_out(void *kpage);

/* Swap disk에서 Page 읽기 (swap in) */
void swap_in(size_t slot_idx, void *kpage);

/* Swap slot 해제 */
void swap_free(size_t slot_idx);

#endif /* vm/swap.h */