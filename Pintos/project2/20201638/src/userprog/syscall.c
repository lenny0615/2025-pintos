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

static bool valid_pointer(const void *ptr) {
    if (ptr == NULL)
        return false;
    if (!is_user_vaddr(ptr))
        return false;
    if (pagedir_get_page(thread_current()->pagedir, ptr) == NULL)
        return false;
    return true;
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
    if (!valid_pointer(str))
        return false;
    
    for (int i = 0; i < 4096; i++) {
        if (!valid_pointer(str + i))
            return false;
        if (str[i] == '\0')
            return true;
    }
    return false;
}

static bool valid_buffer(const void *buffer, unsigned size) {
    if (size == 0)
        return true;
    if (!valid_pointer(buffer))
        return false;
    if (!valid_pointer(buffer + size - 1))
        return false;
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
            if (!valid_pointer(cmd_line)) {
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

            if (!valid_buffer(write_buffer, write_size)) {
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

            if (!valid_buffer(read_buffer, read_size)) {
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