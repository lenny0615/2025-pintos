#ifndef VM_PAGE_H
#define VM_PAGE_H

#include <hash.h>
#include "filesys/off_t.h"
#include "threads/synch.h"

/* Page의 타입을 정의 */
enum page_type
{
    PAGE_FILE,      /* 파일로부터 로드된 페이지 */
    PAGE_SWAP,      /* Swap disk에 있는 페이지 */
    PAGE_ZERO,      /* Zero-initialized 페이지 (BSS segment 등) */
    PAGE_MMAP       /* Memory-mapped file 페이지 */
};

/* Supplemental Page Table Entry (SPTE) */
struct sup_page_table_entry
{
    void *upage;                    /* User virtual address (page-aligned) */
    enum page_type type;            /* 페이지 타입 */
    
    bool writable;                  /* 쓰기 가능 여부 */
    bool loaded;                    /* 메모리에 로드되었는지 여부 */
    
    /* FILE 관련 정보 */
    struct file *file;              /* 페이지가 로드될 파일 */
    off_t file_offset;              /* 파일 내 offset */
    uint32_t read_bytes;            /* 파일에서 읽을 바이트 수 */
    uint32_t zero_bytes;            /* 0으로 채울 바이트 수 */
    
    /* SWAP 관련 정보 */
    size_t swap_slot;               /* Swap disk의 slot 번호 */
    
    /* MMAP 관련 정보 */
    int mapid;                      /* Memory mapping ID */
    
    struct hash_elem elem;          /* Hash table element */
};

/* Supplemental Page Table 초기화 */
void sup_page_table_init(struct hash *spt);

/* Supplemental Page Table 해제 */
void sup_page_table_destroy(struct hash *spt);

/* SPTE 생성 및 추가 */
bool sup_page_table_insert_file(struct hash *spt, void *upage,
                                 struct file *file, off_t offset,
                                 uint32_t read_bytes, uint32_t zero_bytes,
                                 bool writable);

bool sup_page_table_insert_zero(struct hash *spt, void *upage, bool writable);

bool sup_page_table_insert_mmap(struct hash *spt, void *upage,
                                 struct file *file, off_t offset,
                                 uint32_t read_bytes, uint32_t zero_bytes,
                                 int mapid);

/* SPTE 검색 */
struct sup_page_table_entry *sup_page_table_lookup(struct hash *spt, void *upage);

/* SPTE 삭제 */
void sup_page_table_remove(struct hash *spt, struct sup_page_table_entry *spte);

/* 페이지를 실제로 메모리에 로드 */
bool load_page(struct sup_page_table_entry *spte);

/* 페이지를 파일로부터 로드 */
bool load_page_from_file(struct sup_page_table_entry *spte);

/* 페이지를 swap으로부터 로드 */
bool load_page_from_swap(struct sup_page_table_entry *spte);

/* Stack growth를 위한 페이지 할당 */
bool grow_stack(void *upage);

#endif /* vm/page.h */