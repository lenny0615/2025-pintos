#include "userprog/syscall.h"
#include <stdio.h>
#include <syscall-nr.h>
#include "threads/interrupt.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "userprog/pagedir.h"
#include "devices/shutdown.h"
#include "devices/input.h"
#include "lib/kernel/console.h"
#include "userprog/process.h"
#include "filesys/filesys.h"  
#include "filesys/file.h"     
#include "threads/synch.h"
#ifdef VM
#include "vm/page.h"
#include "vm/frame.h" 
#endif
#include <string.h> 
#include <stdbool.h>          


static void syscall_handler (struct intr_frame *);
static void exit_with_error(void);

bool sys_create(const char *file, unsigned initial_size);
bool sys_remove(const char *file);
int sys_open(const char *file);
void sys_close(int fd);
int sys_filesize(int fd);
int sys_read(int fd, void *buffer, unsigned size);
int sys_write(int fd, const void *buffer, unsigned size);
void sys_seek(int fd, unsigned position);
unsigned sys_tell(int fd);

static struct lock filesys_lock;

/* FIX: Lazy loading을 고려한 포인터 검증 함수 */
static bool valid_pointer(const void *ptr) {
    if (ptr == NULL)
        return false;
    if (!is_user_vaddr(ptr))
        return false;
    
    /* 먼저 pagedir에서 확인 */
    if (pagedir_get_page(thread_current()->pagedir, ptr) != NULL)
        return true;
    
#ifdef VM
    /* Lazy loading: supplemental page table에서 확인 */
    struct sup_page_table_entry *spte = 
        sup_page_table_lookup(&thread_current()->sup_page_table, pg_round_down(ptr));
    if (spte != NULL)
        return true;
#endif
    
    return false;
}

/* FIX: Stack growth를 고려한 포인터 검증 (write용) */
static bool valid_pointer_write(const void *ptr, void *esp) {
    if (ptr == NULL)
        return false;
    if (!is_user_vaddr(ptr))
        return false;
    
    /* 먼저 pagedir에서 확인 */
    if (pagedir_get_page(thread_current()->pagedir, ptr) != NULL)
        return true;
    
#ifdef VM
    /* Lazy loading: supplemental page table에서 확인 */
    struct sup_page_table_entry *spte = 
        sup_page_table_lookup(&thread_current()->sup_page_table, pg_round_down(ptr));
    if (spte != NULL)
        return true;
    
    /* Stack growth 체크: esp 아래 32바이트까지 허용 (PUSH 명령 고려) */
    void *stack_limit = (void *)((uint8_t *)PHYS_BASE - (1 << 20)); /* 1MB stack limit */
    if (ptr >= stack_limit && ptr < PHYS_BASE && 
        (ptr >= esp || (uint8_t *)esp - (uint8_t *)ptr <= 32)) {
        return true;
    }
#endif
    
    return false;
}

static void exit_with_error(void) {
    char thread_name_only[256];
    const char *full_name = thread_current()->name;
    int i;
    for (i = 0; i < strlen(full_name) + 1; ++i) {
        if (full_name[i] == ' ') {
            break;
        }
    }
    strlcpy(thread_name_only, full_name, i + 1);
    printf("%s: exit(-1)\n", thread_name_only);
    thread_current()->exit_status = -1;
    thread_exit();
}

static bool valid_string(const char *str) {
    if (str == NULL)
        return false;
    if (!is_user_vaddr(str))
        return false;
    
    /* 문자열의 시작 주소가 유효한지 확인 */
    if (pagedir_get_page(thread_current()->pagedir, str) == NULL) {
#ifdef VM
        struct sup_page_table_entry *spte = 
            sup_page_table_lookup(&thread_current()->sup_page_table, pg_round_down(str));
        if (spte == NULL)
            return false;
#else
        return false;
#endif
    }
    
    /* 문자열 끝까지 검증 (페이지 경계 고려) */
    for (int i = 0; i < 4096; i++) {
        const void *check_addr = str + i;
        
        /* 페이지가 바뀔 때마다 유효성 검사 */
        if ((uintptr_t)check_addr % PGSIZE == 0) {
            if (!is_user_vaddr(check_addr))
                return false;
            if (pagedir_get_page(thread_current()->pagedir, check_addr) == NULL) {
#ifdef VM
                struct sup_page_table_entry *spte = 
                    sup_page_table_lookup(&thread_current()->sup_page_table, pg_round_down(check_addr));
                if (spte == NULL)
                    return false;
#else
                return false;
#endif
            }
        }
        
        if (str[i] == '\0')
            return true;
    }
    return false;
}

static bool valid_buffer(const void *buffer, unsigned size, void *esp, bool write) {
    if (size == 0)
        return true;
    
    /* 버퍼의 모든 페이지 검증 */
    const uint8_t *buf = buffer;
    for (unsigned i = 0; i < size; i++) {
        const void *check_addr = buf + i;
        
        /* 각 페이지 시작 또는 첫 바이트/마지막 바이트 검증 */
        if (i == 0 || i == size - 1 || (uintptr_t)check_addr % PGSIZE == 0) {
            if (write) {
                if (!valid_pointer_write(check_addr, esp))
                    return false;
            } else {
                if (!valid_pointer(check_addr))
                    return false;
            }
        }
    }
    return true;
}

void
syscall_init (void) 
{
  intr_register_int (0x30, 3, INTR_ON, syscall_handler, "syscall");
  lock_init(&filesys_lock);
}

static void
syscall_handler (struct intr_frame *f)
{
    int *esp = (int *)f->esp;
    
    if (!valid_pointer(esp)) {
        exit_with_error();  
        return;
    }
    
    int syscall_num = *esp;

    switch (syscall_num) {
        case SYS_HALT:
            shutdown_power_off();
            break;
            
        case SYS_EXIT:
            if(!valid_pointer(esp + 1)) {
                exit_with_error(); 
                return;
            }
            int status = *(esp + 1);
            
            char thread_name_only[256];
            const char *full_name = thread_current()->name;
            int i;
            for (i = 0; i < strlen(full_name) + 1; ++i) {
                if (full_name[i] == ' ') {
                    break;
                }
            }
            strlcpy(thread_name_only, full_name, i + 1);
            
            printf("%s: exit(%d)\n", thread_name_only, status);
            thread_current()->exit_status = status;
            thread_exit();
            break;
            
        case SYS_EXEC:
            if(!valid_pointer(esp + 1)) {
                exit_with_error();
                return;
            }
            const char *cmd_line = (const char *)*(esp + 1);
            if (!valid_string(cmd_line)) {
                exit_with_error();
                return;
            }
            f->eax = process_execute(cmd_line);
            break;
            
        case SYS_WAIT:
            if(!valid_pointer(esp + 1)) {
                exit_with_error();
                return;
            }
            tid_t child_pid = *(esp + 1);
            f->eax = process_wait(child_pid);
            break;
            
        case SYS_WRITE:
            if(!valid_pointer(esp + 1) || !valid_pointer(esp + 2) || !valid_pointer(esp + 3)) {
                exit_with_error();
                return;
            }
            int write_fd = *(esp + 1);
            const void *write_buffer = (const void *)*(esp + 2);
            unsigned write_size = *(esp + 3);

            if (!valid_buffer(write_buffer, write_size, f->esp, false)) {
                exit_with_error();
                return;
            }
            f->eax = sys_write(write_fd, write_buffer, write_size);
            break;
            
        case SYS_READ:
            if(!valid_pointer(esp + 1) || !valid_pointer(esp + 2) || !valid_pointer(esp + 3)) {
                exit_with_error();
                return;
            }
            int read_fd = *(esp + 1);
            void *read_buffer = (void *)*(esp + 2);
            unsigned read_size = *(esp + 3);

            if (!valid_buffer(read_buffer, read_size, f->esp, true)) {
                exit_with_error();
                return;
            }
            f->eax = sys_read(read_fd, read_buffer, read_size);
            break;

        case SYS_CREATE:
            if(!valid_pointer(esp + 1) || !valid_pointer(esp + 2)) {
                exit_with_error();
                return;
            }
            const char *create_file = (const char *)*(esp + 1);
            unsigned initial_size = *(esp + 2);
            
            if (!valid_string(create_file)) {
                exit_with_error();
                return;
            }
            f->eax = sys_create(create_file, initial_size);
            break;

         case SYS_REMOVE:
            if(!valid_pointer(esp + 1)) {
                exit_with_error();
                return;
            }
            const char *remove_file = (const char *)*(esp + 1);
            
            if (!valid_string(remove_file)) {
                exit_with_error();
                return;
            }
            f->eax = sys_remove(remove_file);
            break;

         case SYS_OPEN:
            if(!valid_pointer(esp + 1)) {
                exit_with_error();
                return;
            }
            const char *open_file = (const char *)*(esp + 1);
            
            if (!valid_string(open_file)) {
                exit_with_error();
                return;
            }
            f->eax = sys_open(open_file);
            break;

         case SYS_CLOSE:
            if(!valid_pointer(esp + 1)) {
                exit_with_error();
                return;
            }
            int close_fd = *(esp + 1);
            sys_close(close_fd);
            break;

        case SYS_FILESIZE:
            if(!valid_pointer(esp + 1)) {
                exit_with_error();
                return;
            }
            int filesize_fd = *(esp + 1);
            f->eax = sys_filesize(filesize_fd);
            break;
        
         case SYS_SEEK:
            if(!valid_pointer(esp + 1) || !valid_pointer(esp + 2)) {
                exit_with_error();
                return;
            }
            int seek_fd = *(esp + 1);
            unsigned position = *(esp + 2);
            sys_seek(seek_fd, position);
            break;
        
        case SYS_TELL:
            if(!valid_pointer(esp + 1)) {
                exit_with_error();
                return;
            }
            int tell_fd = *(esp + 1);
            f->eax = sys_tell(tell_fd);
            break;

        case SYS_FIBONACCI:
            if (!valid_pointer(esp + 1)) {
                exit_with_error();
                return;
            }
            int n = *(esp + 1);
            f->eax = fibonacci(n);
            break;

        case SYS_MAX_FOUR_INT:
            if (!valid_pointer(esp + 1) || !valid_pointer(esp + 2) || 
                !valid_pointer(esp + 3) || !valid_pointer(esp + 4)) {
                exit_with_error();
                return;
            }
            int a = *(esp + 1);
            int b = *(esp + 2);
            int c = *(esp + 3);
            int d = *(esp + 4);
            f->eax = max_of_four_int(a, b, c, d);
            break;
#ifdef VM
        case SYS_MMAP:
            if (!valid_pointer(esp + 1) || !valid_pointer(esp + 2)) {
                exit_with_error();
                return;
            }
            int mmap_fd = *(esp + 1);
            void *mmap_addr = (void *)*(esp + 2);
            
            /* FIX: mmap 주소는 매핑되지 않은 주소여야 하므로 valid_pointer 검사 제거 */
            /* 대신 기본적인 NULL 및 user address 검사만 수행 */
            f->eax = sys_mmap(mmap_fd, mmap_addr);
            break;
        case SYS_MUNMAP:
            if (!valid_pointer(esp + 1)) {
                exit_with_error();
                return;
            }
            mapid_t munmap_mapid = *(esp + 1);
            sys_munmap(munmap_mapid);
            break;
#endif

        default:
            printf("Unknown system call: %d\n", syscall_num);
            exit_with_error(); 
    }
}

bool sys_create(const char *file, unsigned initial_size) {
    lock_acquire(&filesys_lock);
    bool result = filesys_create(file, initial_size);
    lock_release(&filesys_lock);
    return result;
}

bool sys_remove(const char *file) {
    lock_acquire(&filesys_lock);
    bool result = filesys_remove(file);
    lock_release(&filesys_lock);
    return result;
}

int sys_open(const char *file) {
    lock_acquire(&filesys_lock);
    
    struct file *f = filesys_open(file);
    if (f == NULL) {
        lock_release(&filesys_lock);
        return -1;
    }
    
    struct thread *cur = thread_current();
    
    int fd = cur->next_fd;
    while (fd < 128 && cur->fd_table[fd] != NULL) {
        fd++;
    }
    
    if (fd >= 128) {
        file_close(f);
        lock_release(&filesys_lock);
        return -1; 
    }
    
    cur->fd_table[fd] = f;
    cur->next_fd = fd + 1;
    
    lock_release(&filesys_lock);
    return fd;
}

void sys_close(int fd) {
    if (fd < 2 || fd >= 128)
        return;
    
    struct thread *cur = thread_current();
    
    lock_acquire(&filesys_lock);
    
    if (cur->fd_table[fd] != NULL) {
        file_close(cur->fd_table[fd]);
        cur->fd_table[fd] = NULL;
    }
    
    lock_release(&filesys_lock);
}

int sys_filesize(int fd) {
    if (fd < 2 || fd >= 128)
        return -1;
    
    struct thread *cur = thread_current();
    
    lock_acquire(&filesys_lock);
    
    if (cur->fd_table[fd] == NULL) {
        lock_release(&filesys_lock);
        return -1;
    }
    
    int size = file_length(cur->fd_table[fd]);
    
    lock_release(&filesys_lock);
    return size;
}
int sys_read(int fd, void *buffer, unsigned size) {
    if (fd == 0) {  
        unsigned i;
        for (i = 0; i < size; i++) {
            ((char *)buffer)[i] = input_getc();
        }
        return size;
    }
    
    if (fd < 2 || fd >= 128)
        return -1;
    
    struct thread *cur = thread_current();
    
    lock_acquire(&filesys_lock);
    
    if (cur->fd_table[fd] == NULL) {
        lock_release(&filesys_lock);
        return -1;
    }
    
    int bytes_read = file_read(cur->fd_table[fd], buffer, size);
    
    lock_release(&filesys_lock);
    return bytes_read;
}

int sys_write(int fd, const void *buffer, unsigned size) {
    if (fd == 1) {  
        putbuf(buffer, size);
        return size;
    }
    
    if (fd < 2 || fd >= 128)
        return -1;
    
    struct thread *cur = thread_current();
    
    lock_acquire(&filesys_lock);
    
    if (cur->fd_table[fd] == NULL) {
        lock_release(&filesys_lock);
        return -1;
    }
    
    int bytes_written = file_write(cur->fd_table[fd], buffer, size);
    
    lock_release(&filesys_lock);
    return bytes_written;
}
void sys_seek(int fd, unsigned position) {
    if (fd < 2 || fd >= 128)
        return;
    
    struct thread *cur = thread_current();
    
    lock_acquire(&filesys_lock);
    
    if (cur->fd_table[fd] != NULL) {
        file_seek(cur->fd_table[fd], position);
    }
    
    lock_release(&filesys_lock);
}

unsigned sys_tell(int fd) {
    if (fd < 2 || fd >= 128)
        return 0;
    
    struct thread *cur = thread_current();
    
    lock_acquire(&filesys_lock);
    
    if (cur->fd_table[fd] == NULL) {
        lock_release(&filesys_lock);
        return 0;
    }
    
    unsigned pos = file_tell(cur->fd_table[fd]);
    
    lock_release(&filesys_lock);
    return pos;
}
int fibonacci(int n) {
    if (n <= 0) return 0;
    if (n == 1) return 1;
    
    int a = 0, b = 1, temp;
    for (int i = 2; i <= n; i++) {
        temp = a + b;
        a = b;
        b = temp;
    }
    return b;
}

int max_of_four_int(int a, int b, int c, int d) {
    int max = a;
    if (b > max) max = b;
    if (c > max) max = c;
    if (d > max) max = d;
    return max;
}

#ifdef VM
/* Helper function declarations */
static struct mmap_entry *find_mmap_entry(mapid_t mapid);
static bool is_valid_mmap_addr(void *addr, size_t length);

/* Map a file into memory */
mapid_t
sys_mmap(int fd, void *addr)
{
    struct thread *cur = thread_current();
    struct file *file;
    struct file *reopened_file;
    off_t file_size;
    void *upage;
    
    /* Validation checks */
    
    /* 1. fd must be valid (not stdin/stdout) */
    if (fd == 0 || fd == 1)
        return MAP_FAILED;
    
    if (fd < 2 || fd >= 128)
        return MAP_FAILED;
    
    /* 2. Get file from fd table */
    file = cur->fd_table[fd];
    if (file == NULL)
        return MAP_FAILED;
    
    /* 3. File must have non-zero length */
    file_size = file_length(file);
    if (file_size == 0)
        return MAP_FAILED;
    
    /* 4. addr must be page-aligned */
    if (pg_ofs(addr) != 0)
        return MAP_FAILED;
    
    /* 5. addr must not be 0 (NULL) */
    if (addr == 0)
        return MAP_FAILED;
    
    /* 6. Check if addr range is valid and not already mapped */
    if (!is_valid_mmap_addr(addr, file_size))
        return MAP_FAILED;
    
    /* Reopen file to get independent file handle */
    reopened_file = file_reopen(file);
    if (reopened_file == NULL)
        return MAP_FAILED;
    
    /* Create mmap entry */
    struct mmap_entry *mentry = malloc(sizeof(struct mmap_entry));
    if (mentry == NULL) {
        file_close(reopened_file);
        return MAP_FAILED;
    }
    
    mentry->mapid = cur->next_mapid++;
    mentry->file = reopened_file;
    mentry->addr = addr;
    mentry->size = file_size;
    
    /* Add pages to supplemental page table */
    upage = addr;
    off_t ofs = 0;
    size_t read_bytes = file_size;
    
    while (read_bytes > 0) {
        size_t page_read_bytes = read_bytes < PGSIZE ? read_bytes : PGSIZE;
        size_t page_zero_bytes = PGSIZE - page_read_bytes;
        
        /* FIX: 모든 페이지가 같은 reopened_file을 공유하도록 수정 */
        /* 개별 file handle을 만들지 않음 - munmap에서 한 번만 닫음 */
        
        /* Insert into supplemental page table */
        if (!sup_page_table_insert_mmap(&cur->sup_page_table, upage,
                                         reopened_file, ofs,
                                         page_read_bytes, page_zero_bytes,
                                         mentry->mapid)) {
            /* Rollback */
            void *rollback_page = addr;
            while (rollback_page < upage) {
                struct sup_page_table_entry *spte = 
                    sup_page_table_lookup(&cur->sup_page_table, rollback_page);
                if (spte != NULL) {
                    sup_page_table_remove(&cur->sup_page_table, spte);
                }
                rollback_page += PGSIZE;
            }
            file_close(reopened_file);
            free(mentry);
            return MAP_FAILED;
        }
        
        /* Advance */
        read_bytes -= page_read_bytes;
        upage += PGSIZE;
        ofs += page_read_bytes;
    }
    
    /* Add to mmap list */
    list_push_back(&cur->mmap_list, &mentry->elem);
    
    return mentry->mapid;
}

/* Unmap a memory-mapped file */
void
sys_munmap(mapid_t mapid)
{
    struct thread *cur = thread_current();
    struct mmap_entry *mentry = find_mmap_entry(mapid);
    
    if (mentry == NULL)
        return;
    
    /* Unmap all pages */
    void *upage = mentry->addr;
    size_t remaining = mentry->size;
    
    while (remaining > 0) {
        struct sup_page_table_entry *spte = 
            sup_page_table_lookup(&cur->sup_page_table, upage);
        
        if (spte != NULL) {
            /* If page is loaded and dirty, write back to file */
            if (spte->loaded) {
                void *kpage = pagedir_get_page(cur->pagedir, upage);
                
                if (kpage != NULL && pagedir_is_dirty(cur->pagedir, upage)) {
                    /* Write back to file */
                    file_write_at(mentry->file, kpage, spte->read_bytes, spte->file_offset);
                }
                
                /* Free frame */
                if (kpage != NULL) {
                    frame_free(kpage);
                    pagedir_clear_page(cur->pagedir, upage);
                }
            }
            
            /* FIX: 개별 페이지의 file handle을 닫지 않음 (모두 같은 파일 공유) */
            
            /* Remove from supplemental page table */
            sup_page_table_remove(&cur->sup_page_table, spte);
        }
        
        size_t page_size = remaining < PGSIZE ? remaining : PGSIZE;
        upage += PGSIZE;
        remaining -= page_size;
    }
    
    /* Close the main file handle (한 번만 닫음) */
    file_close(mentry->file);
    
    /* Remove from mmap list */
    list_remove(&mentry->elem);
    free(mentry);
}

/* Find mmap entry by mapid */
static struct mmap_entry *
find_mmap_entry(mapid_t mapid)
{
    struct thread *cur = thread_current();
    struct list_elem *e;
    
    for (e = list_begin(&cur->mmap_list); e != list_end(&cur->mmap_list);
         e = list_next(e)) {
        struct mmap_entry *mentry = list_entry(e, struct mmap_entry, elem);
        if (mentry->mapid == mapid)
            return mentry;
    }
    
    return NULL;
}

/* Check if address range is valid for mmap */
static bool
is_valid_mmap_addr(void *addr, size_t length)
{
    struct thread *cur = thread_current();
    void *upage = addr;
    size_t remaining = length;
    
    /* Check all pages in the range */
    while (remaining > 0) {
        /* Must be user virtual address */
        if (!is_user_vaddr(upage))
            return false;
        
        /* Must not overlap with existing pages */
        if (pagedir_get_page(cur->pagedir, upage) != NULL)
            return false;
        
        /* Must not overlap with existing SPT entries */
        if (sup_page_table_lookup(&cur->sup_page_table, upage) != NULL)
            return false;
        
        upage += PGSIZE;
        remaining -= (remaining < PGSIZE ? remaining : PGSIZE);
    }
    
    return true;
}

/* Unmap all memory-mapped files for current thread (called at process exit) */
void
munmap_all(void)
{
    struct thread *cur = thread_current();
    struct list_elem *e;
    
    while (!list_empty(&cur->mmap_list)) {
        e = list_begin(&cur->mmap_list);
        struct mmap_entry *mentry = list_entry(e, struct mmap_entry, elem);
        sys_munmap(mentry->mapid);
    }
}
#endif /* VM */