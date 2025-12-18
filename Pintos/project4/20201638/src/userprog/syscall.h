#ifndef USERPROG_SYSCALL_H
#define USERPROG_SYSCALL_H

#include <stddef.h>

/* Memory mapped file identifier type */
typedef int mapid_t;
#define MAP_FAILED ((mapid_t) -1)

void syscall_init(void);
int fibonacci(int n);
int max_of_four_int(int a, int b, int c, int d);

/* Project 4: Memory Mapped Files */
mapid_t sys_mmap(int fd, void *addr);
void sys_munmap(mapid_t mapid);
#endif /* userprog/syscall.h */
