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

static bool valid_pointer(const void *ptr) {
    if (ptr == NULL)
        return false;
    if (!is_user_vaddr(ptr))
        return false;
    if (pagedir_get_page(thread_current()->pagedir, ptr) == NULL)
        return false;
    return true;
}

void
syscall_init (void) 
{
  intr_register_int (0x30, 3, INTR_ON, syscall_handler, "syscall");
}

static void
syscall_handler (struct intr_frame *f)
{
  printf("[DEBUG] syscall_handler called\n");
   int *esp = (int *)f->esp;
    
    if (!valid_pointer(esp)) {
        thread_exit();
        return;
    }
    
    int syscall_num = *esp;

    switch (syscall_num) {
        case SYS_HALT:
            shutdown_power_off();
            break;
        case SYS_EXIT:
            if(!valid_pointer(esp + 1)) {
                thread_exit();
                return;
            }
            int status = *(esp + 1);

            printf("%s: exit(%d)\n", thread_current()->name, status);
            thread_current()->exit_status = status;
            thread_exit();
            break;
        case SYS_EXEC:
            if(!valid_pointer(esp + 1)) {
                thread_exit();
                return;
            }
            const char *cmd_line = *(esp + 1);
            if (!valid_pointer(cmd_line) || !valid_pointer(cmd_line + strlen(cmd_line) - 1)) {
                thread_exit();
                return;
            }
            const char *ptr = cmd_line;
            while (valid_pointer(ptr) && *ptr != '\0') {
                ptr++;
            }
            if (!valid_pointer(ptr)) {
                thread_exit();
                return;
            }
            f->eax = process_execute(cmd_line);
            break;
        case SYS_WAIT:
            if(!valid_pointer(esp + 1)) {
                thread_exit();
                return;
            }
            tid_t child_pid = *(esp + 1);
            f->eax = process_wait(child_pid);
            break;
        case SYS_WRITE:
            printf("[DEBUG] write syscall called\n");
            if(!valid_pointer(esp + 1) || !valid_pointer(esp + 2) || !valid_pointer(esp + 3)) {
                thread_exit();
                return;
            }
            int fd = *(esp + 1);
            const void *buffer = *(esp + 2);
            unsigned size = *(esp + 3);
             printf("[DEBUG] fd=%d, buffer=%p, size=%u\n", fd, buffer, size);

            if (fd == 1) { // STDOUT
               printf("[DEBUG] calling putbuf\n");
                if (!valid_pointer(buffer) || !valid_pointer(buffer + size - 1)) {
                    thread_exit();
                    return;
                }
              putbuf(buffer, size);
              printf("[DEBUG] putbuf done\n");
              f->eax = size;
            } else {
              printf("[DEBUG] fd is not 1, not writing to stdout\n");
              f->eax = -1;
            }
            break;
        case SYS_READ:
        {
            if(!valid_pointer(esp + 1) || !valid_pointer(esp + 2) || !valid_pointer(esp + 3)) {
                thread_exit();
                return;
            }
            int fd = *(esp + 1);
            void *buffer = *(esp + 2);
            unsigned size = *(esp + 3);

            if (fd == 0) { // STDIN
                if (!valid_pointer(buffer) || !valid_pointer(buffer + size - 1)) {
                    thread_exit();
                    return;
                }
                for (unsigned i = 0; i < size; i++) {
                    ((char *)buffer)[i] = input_getc();
                }
                f->eax = size;
            } else {
                f->eax = -1;
            }
            break;
        }
        break;
        default:
            printf("Unknown system call: %d\n", syscall_num);
            thread_exit();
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
