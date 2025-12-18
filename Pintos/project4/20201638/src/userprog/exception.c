#include "userprog/exception.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "userprog/gdt.h"
#include "userprog/pagedir.h"
#include "threads/interrupt.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "vm/page.h"
#include "vm/frame.h"

/* Number of page faults processed. */
static long long page_fault_cnt;

static void kill (struct intr_frame *);
static void page_fault (struct intr_frame *);
static bool handle_mm_fault (void *fault_addr, bool write, void *esp);
static bool is_valid_stack_access (void *fault_addr, void *esp);

/* Maximum stack size: 8MB */
#define MAX_STACK_SIZE (8 * 1024 * 1024)

/* Registers handlers for interrupts that can be caused by user
   programs.

   In a real Unix-like OS, most of these interrupts would be
   passed along to the user process in the form of signals, as
   described in [SV-386] 3-24 and 3-25, but we don't implement
   signals.  Instead, we'll make them simply kill the user
   process.

   Page faults are an exception.  Here they are treated the same
   way as other exceptions, but this will need to change to
   implement virtual memory.

   Refer to [IA32-v3a] section 5.15 "Exception and Interrupt
   Reference" for a description of each of these exceptions. */
void
exception_init (void) 
{
  /* These exceptions can be raised explicitly by a user program,
     e.g. via the INT, INT3, INTO, and BOUND instructions.  Thus,
     we set DPL==3, meaning that user programs are allowed to
     invoke them via these instructions. */
  intr_register_int (3, 3, INTR_ON, kill, "#BP Breakpoint Exception");
  intr_register_int (4, 3, INTR_ON, kill, "#OF Overflow Exception");
  intr_register_int (5, 3, INTR_ON, kill,
                     "#BR BOUND Range Exceeded Exception");

  /* These exceptions have DPL==0, preventing user processes from
     invoking them via the INT instruction.  They can still be
     caused indirectly, e.g. #DE can be caused by dividing by
     0.  */
  intr_register_int (0, 0, INTR_ON, kill, "#DE Divide Error");
  intr_register_int (1, 0, INTR_ON, kill, "#DB Debug Exception");
  intr_register_int (6, 0, INTR_ON, kill, "#UD Invalid Opcode Exception");
  intr_register_int (7, 0, INTR_ON, kill,
                     "#NM Device Not Available Exception");
  intr_register_int (11, 0, INTR_ON, kill, "#NP Segment Not Present");
  intr_register_int (12, 0, INTR_ON, kill, "#SS Stack Fault Exception");
  intr_register_int (13, 0, INTR_ON, kill, "#GP General Protection Exception");
  intr_register_int (16, 0, INTR_ON, kill, "#MF x87 FPU Floating-Point Error");
  intr_register_int (19, 0, INTR_ON, kill,
                     "#XF SIMD Floating-Point Exception");

  /* Most exceptions can be handled with interrupts turned on.
     We need to disable interrupts for page faults because the
     fault address is stored in CR2 and needs to be preserved. */
  intr_register_int (14, 0, INTR_OFF, page_fault, "#PF Page-Fault Exception");
}

/* Prints exception statistics. */
void
exception_print_stats (void) 
{
  printf ("Exception: %lld page faults\n", page_fault_cnt);
}

/* Handler for an exception (probably) caused by a user process. */
static void
kill (struct intr_frame *f) 
{
  /* This interrupt is one (probably) caused by a user process.
     For example, the process might have tried to access unmapped
     virtual memory (a page fault).  For now, we simply kill the
     user process.  Later, we'll want to handle page faults in
     the kernel.  Real Unix-like operating systems pass most
     exceptions back to the process via signals, but we don't
     implement them. */
     
  /* The interrupt frame's code segment value tells us where the
     exception originated. */
  switch (f->cs)
    {
    case SEL_UCSEG:
      /* User's code segment, so it's a user exception, as we
         expected.  Kill the user process.  */
      printf ("%s: dying due to interrupt %#04x (%s).\n",
              thread_name (), f->vec_no, intr_name (f->vec_no));
      intr_dump_frame (f);
      thread_exit (); 

    case SEL_KCSEG:
      /* Kernel's code segment, which indicates a kernel bug.
         Kernel code shouldn't throw exceptions.  (Page faults
         may cause kernel exceptions--but they shouldn't arrive
         here.)  Panic the kernel to make the point.  */
      intr_dump_frame (f);
      PANIC ("Kernel bug - unexpected interrupt in kernel"); 

    default:
      /* Some other code segment?  Shouldn't happen.  Panic the
         kernel. */
      printf ("Interrupt %#04x (%s) in unknown segment %04x\n",
             f->vec_no, intr_name (f->vec_no), f->cs);
      thread_exit ();
    }
}

/* Page fault handler - Project 4: Virtual Memory */
static void
page_fault (struct intr_frame *f) 
{
  bool not_present;  /* True: not-present page, false: writing r/o page. */
  bool write;        /* True: access was write, false: access was read. */
  bool user;         /* True: access by user, false: access by kernel. */
  void *fault_addr;  /* Fault address. */

  /* Obtain faulting address, the virtual address that was
     accessed to cause the fault.  It may point to code or to
     data.  It is not necessarily the address of the instruction
     that caused the fault (that's f->eip).
     See [IA32-v2a] "MOV--Move to/from Control Registers" and
     [IA32-v3a] 5.15 "Interrupt 14--Page Fault Exception
     (#PF)". */
  asm ("movl %%cr2, %0" : "=r" (fault_addr));

  /* Turn interrupts back on (they were only off so that we could
     be assured of reading CR2 before it changed). */
  intr_enable ();

  /* Count page faults. */
  page_fault_cnt++;

  /* Determine cause. */
  not_present = (f->error_code & PF_P) == 0;
  write = (f->error_code & PF_W) != 0;
  user = (f->error_code & PF_U) != 0;

  /* FIX: Handle page faults for user addresses, regardless of whether
     the fault occurred in user or kernel mode.
     
     Kernel mode page faults on user addresses can happen during system calls
     (e.g., sys_read writing to a lazy-loaded buffer).
     
     We use f->esp for user mode faults, but for kernel mode faults,
     we need to use the thread's saved user esp. */
  
  void *esp_to_use;
  if (user) {
    esp_to_use = f->esp;
  } else {
    /* In kernel mode, f->esp is kernel stack pointer.
       We need user's esp which was saved when entering kernel.
       For simplicity, we can be more permissive with stack growth
       in kernel mode, or use thread's esp if available. */
    esp_to_use = f->esp;  /* This is a simplification */
  }
  
  /* Try to handle the page fault if it's a not-present fault
     on a user address */
  if (not_present && is_user_vaddr(fault_addr)) {
    if (handle_mm_fault(fault_addr, write, esp_to_use)) {
      /* Page fault handled successfully */
      return;
    }
  }

  /* Invalid page fault - terminate process if user context */
  if (user) {
    char thread_name_only[256];
    const char *full_name = thread_current()->name;
    size_t i;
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

  /* Kernel page fault - check if it was accessing user memory during syscall */
  if (!user && is_user_vaddr(fault_addr)) {
    /* Kernel was accessing user memory that couldn't be resolved.
       This is a bad pointer passed to syscall - kill the process. */
    char thread_name_only[256];
    const char *full_name = thread_current()->name;
    size_t i;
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

  /* True kernel page fault - this is a bug */
  printf ("Page fault at %p: %s error %s page in %s context.\n",
          fault_addr,
          not_present ? "not present" : "rights violation",
          write ? "writing" : "reading",
          user ? "user" : "kernel");
  kill (f);
}

/* Handle memory management fault */
static bool
handle_mm_fault (void *fault_addr, bool write, void *esp)
{
  struct thread *cur = thread_current();
  void *fault_page = pg_round_down(fault_addr);
  
  /* Check if fault address is valid user address */
  if (!is_user_vaddr(fault_addr))
    return false;
  
  /* Check if fault address is in valid range */
  if (fault_addr < (void *)0x08048000)  /* Below code segment */
    return false;
  
  /* Look up the page in supplemental page table */
  struct sup_page_table_entry *spte = sup_page_table_lookup(&cur->sup_page_table, 
                                                              fault_page);
  
  if (spte != NULL) {
    /* Case 1: Page is in supplemental page table - load it */
    
    /* Check write permission */
    if (write && !spte->writable)
      return false;
    
    /* Load the page */
    return load_page(spte);
  }
  else {
    /* Case 2: Check if this is a valid stack access */
    if (is_valid_stack_access(fault_addr, esp)) {
      /* Grow the stack */
      return grow_stack(fault_page);
    }
  }
  
  /* Invalid page fault */
  return false;
}

/* Check if the fault is a valid stack access */
static bool
is_valid_stack_access (void *fault_addr, void *esp)
{
  /* Check if fault address is below PHYS_BASE */
  if (fault_addr >= PHYS_BASE)
    return false;
  
  /* Check if within 8MB stack limit */
  if (PHYS_BASE - fault_addr > MAX_STACK_SIZE)
    return false;
  
  /* Valid stack access: fault_addr must be at or above esp - 32
     The 32-byte allowance handles PUSHA instruction which can 
     access up to 32 bytes below esp.
     
     Access further below esp (like esp - 4096) is INVALID and 
     should cause process termination. */
  if (fault_addr >= esp - 32)
    return true;
  
  return false;
}