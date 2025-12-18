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

static void syscall_handler (struct intr_frame *);
static void exit_with_error(void);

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

void
syscall_init (void) 
{
  intr_register_int (0x30, 3, INTR_ON, syscall_handler, "syscall");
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
            int fd = *(esp + 1);
            const void *buffer = (const void *)*(esp + 2);
            unsigned size = *(esp + 3);

            if (fd == 1) { // STDOUT
                if (!valid_pointer(buffer) || !valid_pointer(buffer + size - 1)) {
                    exit_with_error();
                    return;
                }
                putbuf(buffer, size);
                f->eax = size;
            } else {
                f->eax = -1;
            }
            break;
            
        case SYS_READ:
            if(!valid_pointer(esp + 1) || !valid_pointer(esp + 2) || !valid_pointer(esp + 3)) {
                exit_with_error();
                return;
            }
            int read_fd = *(esp + 1);
            void *read_buffer = (void *)*(esp + 2);
            unsigned read_size = *(esp + 3);

            if (read_fd == 0) { // STDIN
                if (!valid_pointer(read_buffer) || !valid_pointer(read_buffer + read_size - 1)) {
                    exit_with_error();
                    return;
                }
                for (unsigned i = 0; i < read_size; i++) {
                    ((char *)read_buffer)[i] = input_getc();
                }
                f->eax = read_size;
            } else {
                f->eax = -1;
            }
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