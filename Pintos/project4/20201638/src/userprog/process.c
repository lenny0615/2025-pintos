#include "userprog/process.h"
#include "filesys/directory.h"
#include "filesys/file.h"
#include "filesys/filesys.h"
#include "threads/flags.h"
#include "threads/init.h"
#include "threads/interrupt.h"
#include "threads/palloc.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "userprog/gdt.h"
#include "userprog/pagedir.h"
#include "userprog/tss.h"
#ifdef VM
#include "vm/page.h"
#include "vm/frame.h"
#endif
#include <debug.h>
#include <inttypes.h>
#include <round.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static thread_func start_process NO_RETURN;
static bool load(const char *cmdline, void (**eip)(void), void **esp);

static int parse_arguments(char *cmd_line, char **argv);
static void construct_stack(void **esp, int argc, char **argv);

tid_t process_execute(const char *file_name)
{
    char *fn_copy;
    tid_t tid;

    fn_copy = palloc_get_page(0);
    if (fn_copy == NULL)
        return TID_ERROR;
    strlcpy(fn_copy, file_name, PGSIZE);

    int i;
    char real_file_name[256];
    for (i = 0; i < (int)strlen(file_name) + 1; ++i)
    {
        if (file_name[i] == ' ')
            break;
    }
    strlcpy(real_file_name, file_name, i + 1);

    struct file *chk = filesys_open(real_file_name);
    if (chk == NULL)
    {
        palloc_free_page(fn_copy);
        return -1;
    }
    file_close(chk);

    tid = thread_create(real_file_name, PRI_DEFAULT, start_process, fn_copy);
    if (tid == TID_ERROR) {
        palloc_free_page(fn_copy);
        return TID_ERROR;
    }

    struct thread *child = NULL;
    struct list_elem *e;
    
    for (e = list_begin(&thread_current()->children_threads); 
         e != list_end(&thread_current()->children_threads); 
         e = list_next(e))
    {
        struct thread *t = list_entry(e, struct thread, child_elemental);
        if (t->tid == tid) {
            child = t;
            break;
        }
    }
    
    if (child != NULL) {
        sema_down(&child->load_lock);
        if (!child->load_success) {
            return TID_ERROR;
        }
    }
    
    return tid;
}

static void
start_process(void *file_name_)
{
    char *file_name = file_name_;
    struct intr_frame if_;
    bool success;

    memset(&if_, 0, sizeof if_);
    if_.gs = if_.fs = if_.es = if_.ds = if_.ss = SEL_UDSEG;
    if_.cs = SEL_UCSEG;
    if_.eflags = FLAG_IF | FLAG_MBS;
    success = load(file_name, &if_.eip, &if_.esp);

    palloc_free_page(file_name);

    thread_current()->load_success = success;
    sema_up(&thread_current()->load_lock);

    if (!success)
        thread_exit();

    asm volatile("movl %0, %%esp; jmp intr_exit"
                 :
                 : "g"(&if_)
                 : "memory");
    NOT_REACHED();
}

int process_wait(tid_t child_tid)
{
    struct thread *cur = thread_current();
    struct thread *child = NULL;
    struct list_elem *e;
    
    for (e = list_begin(&cur->children_threads); 
         e != list_end(&cur->children_threads); 
         e = list_next(e))
    {
        struct thread *t = list_entry(e, struct thread, child_elemental);
        if (t->tid == child_tid) {
            child = t;
            break;
        }
    }
    
    if (child == NULL)
        return -1;
    
    sema_down(&child->child_lock);
    int status = child->exit_status;
    list_remove(&child->child_elemental);
    sema_up(&child->remove_lock);
    
    return status;
}

void process_exit(void)
{
    struct thread *cur = thread_current();
    uint32_t *pd;

#ifdef VM
    munmap_all();
#endif
    
    int i;
    for (i = 2; i < 128; i++) {
        if (cur->fd_table[i] != NULL) {
            file_close(cur->fd_table[i]);
            cur->fd_table[i] = NULL;
        }
    }
    
    if (cur->executable != NULL) {
        file_allow_write(cur->executable);
        file_close(cur->executable);
        cur->executable = NULL;
    }

#ifdef VM
    if (cur->pagedir != NULL) {
        struct hash_iterator iter;
        hash_first(&iter, &cur->sup_page_table);
        while (hash_next(&iter)) {
            struct sup_page_table_entry *spte = hash_entry(hash_cur(&iter), 
                                                            struct sup_page_table_entry, elem);
            if (spte->loaded) {
                void *kpage = pagedir_get_page(cur->pagedir, spte->upage);
                if (kpage != NULL) {
                    /* Only remove from frame table, don't palloc_free 
                       because pagedir_destroy will free the pages */
                    frame_remove_entry(kpage);
                }
            }
        }
    }
    
    sup_page_table_destroy(&cur->sup_page_table);
#endif

    pd = cur->pagedir;
    if (pd != NULL)
    {
        cur->pagedir = NULL;
        pagedir_activate(NULL);
        pagedir_destroy(pd);
    }
    sema_up(&(cur->child_lock));
    sema_down(&(cur->remove_lock));
}

void process_activate(void)
{
    struct thread *t = thread_current();
    pagedir_activate(t->pagedir);
    tss_update();
}

typedef uint32_t Elf32_Word, Elf32_Addr, Elf32_Off;
typedef uint16_t Elf32_Half;

#define PE32Wx PRIx32
#define PE32Ax PRIx32
#define PE32Ox PRIx32
#define PE32Hx PRIx16

struct Elf32_Ehdr
{
    unsigned char e_ident[16];
    Elf32_Half e_type;
    Elf32_Half e_machine;
    Elf32_Word e_version;
    Elf32_Addr e_entry;
    Elf32_Off e_phoff;
    Elf32_Off e_shoff;
    Elf32_Word e_flags;
    Elf32_Half e_ehsize;
    Elf32_Half e_phentsize;
    Elf32_Half e_phnum;
    Elf32_Half e_shentsize;
    Elf32_Half e_shnum;
    Elf32_Half e_shstrndx;
};

struct Elf32_Phdr
{
    Elf32_Word p_type;
    Elf32_Off p_offset;
    Elf32_Addr p_vaddr;
    Elf32_Addr p_paddr;
    Elf32_Word p_filesz;
    Elf32_Word p_memsz;
    Elf32_Word p_flags;
    Elf32_Word p_align;
};

#define PT_NULL 0
#define PT_LOAD 1
#define PT_DYNAMIC 2
#define PT_INTERP 3
#define PT_NOTE 4
#define PT_SHLIB 5
#define PT_PHDR 6
#define PT_STACK 0x6474e551

#define PF_X 1
#define PF_W 2
#define PF_R 4

static bool setup_stack(void **esp);
static bool validate_segment(const struct Elf32_Phdr *, struct file *);
static bool load_segment(struct file *file, off_t ofs, uint8_t *upage,
                         uint32_t read_bytes, uint32_t zero_bytes,
                         bool writable);
static bool install_page(void *upage, void *kpage, bool writable);

bool load(const char *file_name, void (**eip)(void), void **esp)
{
    struct thread *t = thread_current();
    struct Elf32_Ehdr ehdr;
    struct file *file = NULL;
    off_t file_ofs;
    bool success = false;
    int i;

    char *fn_copy;
    char *argv[64];
    int argc;

    t->pagedir = pagedir_create();
    if (t->pagedir == NULL) 
        goto done;
    process_activate();

    fn_copy = malloc(strlen(file_name) + 1);
    if (fn_copy == NULL)
        goto done;
    strlcpy(fn_copy, file_name, strlen(file_name) + 1);

    argc = parse_arguments(fn_copy, argv);

    file = filesys_open(argv[0]);
    if (file == NULL) {
        printf("load: %s: open failed\n", argv[0]);
        goto done; 
    }

    if (file_read(file, &ehdr, sizeof ehdr) != sizeof ehdr 
        || memcmp(ehdr.e_ident, "\177ELF\1\1\1", 7) 
        || ehdr.e_type != 2 
        || ehdr.e_machine != 3 
        || ehdr.e_version != 1 
        || ehdr.e_phentsize != sizeof(struct Elf32_Phdr) 
        || ehdr.e_phnum > 1024)
    {
        printf("load: %s: error loading executable\n", file_name);
        goto done;
    }

    file_ofs = ehdr.e_phoff;
    for (i = 0; i < ehdr.e_phnum; i++)
    {
        struct Elf32_Phdr phdr;

        if (file_ofs < 0 || file_ofs > file_length(file))
            goto done;
        file_seek(file, file_ofs);

        if (file_read(file, &phdr, sizeof phdr) != sizeof phdr)
            goto done;
        file_ofs += sizeof phdr;
        
        switch (phdr.p_type)
        {
        case PT_NULL:
        case PT_NOTE:
        case PT_PHDR:
        case PT_STACK:
        default:
            break;
        case PT_DYNAMIC:
        case PT_INTERP:
        case PT_SHLIB:
            goto done;
        case PT_LOAD:
            if (validate_segment(&phdr, file))
            {
                bool writable = (phdr.p_flags & PF_W) != 0;
                uint32_t file_page = phdr.p_offset & ~PGMASK;
                uint32_t mem_page = phdr.p_vaddr & ~PGMASK;
                uint32_t page_offset = phdr.p_vaddr & PGMASK;
                uint32_t read_bytes, zero_bytes;
                if (phdr.p_filesz > 0)
                {
                    read_bytes = page_offset + phdr.p_filesz;
                    zero_bytes = (ROUND_UP(page_offset + phdr.p_memsz, PGSIZE) - read_bytes);
                }
                else
                {
                    read_bytes = 0;
                    zero_bytes = ROUND_UP(page_offset + phdr.p_memsz, PGSIZE);
                }
                if (!load_segment(file, file_page, (void *)mem_page,
                                  read_bytes, zero_bytes, writable))
                    goto done;
            }
            else
                goto done;
            break;
        }
    }

    if (!setup_stack(esp))
        goto done;

    construct_stack(esp, argc, argv);

    *eip = (void (*)(void))ehdr.e_entry;
    success = true;

done:
    if (success) {
        file_deny_write(file);
        t->executable = file;
    } else {
        if (file != NULL)
            file_close(file);
        t->executable = NULL;
    }
    
    free(fn_copy);
    return success;
}

static bool
validate_segment(const struct Elf32_Phdr *phdr, struct file *file)
{
    if ((phdr->p_offset & PGMASK) != (phdr->p_vaddr & PGMASK))
        return false;
    if (phdr->p_offset > (Elf32_Off)file_length(file))
        return false;
    if (phdr->p_memsz < phdr->p_filesz)
        return false;
    if (phdr->p_memsz == 0)
        return false;
    if (!is_user_vaddr((void *)phdr->p_vaddr))
        return false;
    if (!is_user_vaddr((void *)(phdr->p_vaddr + phdr->p_memsz)))
        return false;
    if (phdr->p_vaddr + phdr->p_memsz < phdr->p_vaddr)
        return false;
    if (phdr->p_vaddr < PGSIZE)
        return false;
    return true;
}

static bool
load_segment(struct file *file, off_t ofs, uint8_t *upage,
             uint32_t read_bytes, uint32_t zero_bytes, bool writable)
{
    ASSERT((read_bytes + zero_bytes) % PGSIZE == 0);
    ASSERT(pg_ofs(upage) == 0);
    ASSERT(ofs % PGSIZE == 0);

    struct thread *t = thread_current();
    
#ifdef VM
    while (read_bytes > 0 || zero_bytes > 0)
    {
        size_t page_read_bytes = read_bytes < PGSIZE ? read_bytes : PGSIZE;
        size_t page_zero_bytes = PGSIZE - page_read_bytes;

        if (page_read_bytes > 0) {
            if (!sup_page_table_insert_file(&t->sup_page_table, upage,
                                             file, ofs, 
                                             page_read_bytes, page_zero_bytes,
                                             writable)) {
                return false;
            }
        } else {
            if (!sup_page_table_insert_zero(&t->sup_page_table, upage, writable)) {
                return false;
            }
        }

        read_bytes -= page_read_bytes;
        zero_bytes -= page_zero_bytes;
        upage += PGSIZE;
        ofs += page_read_bytes;
    }
#else
    file_seek(file, ofs);
    while (read_bytes > 0 || zero_bytes > 0)
    {
        size_t page_read_bytes = read_bytes < PGSIZE ? read_bytes : PGSIZE;
        size_t page_zero_bytes = PGSIZE - page_read_bytes;

        uint8_t *kpage = palloc_get_page(PAL_USER);
        if (kpage == NULL)
            return false;

        if (file_read(file, kpage, page_read_bytes) != (int)page_read_bytes)
        {
            palloc_free_page(kpage);
            return false;
        }
        memset(kpage + page_read_bytes, 0, page_zero_bytes);

        if (!install_page(upage, kpage, writable))
        {
            palloc_free_page(kpage);
            return false;
        }

        read_bytes -= page_read_bytes;
        zero_bytes -= page_zero_bytes;
        upage += PGSIZE;
    }
#endif
    return true;
}

static bool
setup_stack(void **esp)
{
    uint8_t *kpage;
    bool success = false;
    void *upage = ((uint8_t *)PHYS_BASE) - PGSIZE;

    /* Use palloc directly for initial stack page */
    kpage = palloc_get_page(PAL_USER | PAL_ZERO);
    if (kpage != NULL)
    {
        success = install_page(upage, kpage, true);
        if (success) {
            *esp = PHYS_BASE;
            
#ifdef VM
            struct thread *t = thread_current();
            /* Register in supplemental page table */
            if (!sup_page_table_insert_zero(&t->sup_page_table, upage, true)) {
                palloc_free_page(kpage);
                return false;
            }
            
            struct sup_page_table_entry *spte = 
                sup_page_table_lookup(&t->sup_page_table, upage);
            if (spte != NULL)
                spte->loaded = true;
#endif
        }
        else {
            palloc_free_page(kpage);
        }
    }
    return success;
}

static bool
install_page(void *upage, void *kpage, bool writable)
{
    struct thread *t = thread_current();
    return (pagedir_get_page(t->pagedir, upage) == NULL 
            && pagedir_set_page(t->pagedir, upage, kpage, writable));
}

static int parse_arguments(char *cmd_line, char **argv) {
    int argc = 0;
    char *ptr = cmd_line;
    bool in_word = false;
    
    while (*ptr != '\0') {
        if (*ptr == ' ') {
            if (in_word) {
                *ptr = '\0';
                in_word = false;
            }
        } else {
            if (!in_word) {
                argv[argc++] = ptr;
                in_word = true;
                if (argc >= 64) break;
            }
        }
        ptr++;
    }
    return argc;
}

static void construct_stack(void **esp, int argc, char **argv) {
    int i;
    char **argv_addrs = malloc(argc * sizeof(char*));
    
    for (i = argc - 1; i >= 0; i--) {
        int len = strlen(argv[i]) + 1;
        *esp -= len;
        memcpy(*esp, argv[i], len);
        argv_addrs[i] = (char*)*esp;
    }
    
    while ((uintptr_t)*esp % 4 != 0) {
        *esp -= 1;
        *(uint8_t*)*esp = 0;
    }
    
    *esp -= 4;
    *(uint32_t*)*esp = 0;
    
    for (i = argc - 1; i >= 0; i--) {
        *esp -= 4;
        *(uint32_t*)*esp = (uint32_t)argv_addrs[i];
    }
    *esp -= 4;
    *(uint32_t*)*esp = (uint32_t)(*esp + 4);
    
    *esp -= 4;
    *(uint32_t*)*esp = argc;
    
    *esp -= 4;
    *(uint32_t*)*esp = 0;

    free(argv_addrs);
}