#include "threads/thread.h"
#include "threads/flags.h"
#include "threads/interrupt.h"
#include "threads/intr-stubs.h"
#include "threads/palloc.h"
#include "threads/switch.h"
#include "threads/synch.h"
#include "threads/vaddr.h"
#include "devices/timer.h"
#ifdef VM
#include "vm/page.h"
#endif
#include <debug.h>
#include <random.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#ifdef USERPROG
#include "userprog/process.h"
#endif

/* Fixed-point arithmetic for BSD scheduler (17.14 format) */
#define FP_SHIFT_BITS 14
#define FP_SCALE_FACTOR (1 << FP_SHIFT_BITS)
#define TO_FP(n) ((n) * FP_SCALE_FACTOR)
#define TO_INT_TRUNC(x) ((x) / FP_SCALE_FACTOR)
#define TO_INT_ROUND(x) ((x) >= 0 ? ((x) + FP_SCALE_FACTOR / 2) / FP_SCALE_FACTOR : ((x) - FP_SCALE_FACTOR / 2) / FP_SCALE_FACTOR)
#define FP_ADD(x, y) ((x) + (y))
#define FP_SUB(x, y) ((x) - (y))
#define ADD_FP_INT(x, n) ((x) + (n) * FP_SCALE_FACTOR)
#define SUB_FP_INT(x, n) ((x) - (n) * FP_SCALE_FACTOR)
#define MUL_FP(x, y) (((int64_t)(x)) * (y) / FP_SCALE_FACTOR)
#define MUL_FP_INT(x, n) ((x) * (n))
#define DIV_FP(x, y) (((int64_t)(x)) * FP_SCALE_FACTOR / (y))
#define DIV_FP_INT(x, n) ((x) / (n))

#define FP_TO_INT_NEAREST TO_INT_ROUND
#define FP_MULT_INT MUL_FP_INT

#define THREAD_MAGIC 0xcd6abf4b

static struct list ready_list;
static struct list all_list;
static struct thread *idle_thread;
static struct thread *initial_thread;
static struct lock tid_lock;
static struct list sleep_list;
bool thread_prior_aging = false;
static int load_avg;

struct kernel_thread_frame
{
    void *eip;
    thread_func *function;
    void *aux;
};

static long long idle_ticks;
static long long kernel_ticks;
static long long user_ticks;

#define TIME_SLICE 4
static unsigned thread_ticks;

bool thread_mlfqs;

static void kernel_thread(thread_func *, void *aux);
static void idle(void *aux UNUSED);
static struct thread *running_thread(void);
static struct thread *next_thread_to_run(void);
static void init_thread(struct thread *, const char *name, int priority);
static bool is_thread(struct thread *) UNUSED;
static void *alloc_frame(struct thread *, size_t size);
static void schedule(void);
void thread_schedule_tail(struct thread *prev);
static tid_t allocate_tid(void);

void thread_init(void)
{
    ASSERT(intr_get_level() == INTR_OFF);

    lock_init(&tid_lock);
    list_init(&ready_list);
    list_init(&sleep_list);
    list_init(&all_list);
    
    load_avg = 0;

    initial_thread = running_thread();
    init_thread(initial_thread, "main", PRI_DEFAULT);
    initial_thread->status = THREAD_RUNNING;
    initial_thread->tid = allocate_tid();
    
    /* NOTE: VM initialization moved to thread_init_vm() 
       which is called after malloc_init() in init.c */
}

#ifdef VM
/* Initialize VM structures for initial thread.
   Called from init.c after malloc_init(). */
void thread_init_vm(void)
{
#ifdef USERPROG
    sup_page_table_init(&initial_thread->sup_page_table);
    list_init(&initial_thread->mmap_list);
    initial_thread->next_mapid = 1;
#endif
}
#endif

void thread_start(void)
{
    struct semaphore idle_started;
    sema_init(&idle_started, 0);
    thread_create("idle", PRI_MIN, idle, &idle_started);

    intr_enable();

    sema_down(&idle_started);
}

void thread_tick(void)
{
    struct thread *t = thread_current();

    if (t == idle_thread)
        idle_ticks++;
#ifdef USERPROG
    else if (t->pagedir != NULL)
        user_ticks++;
#endif
    else
        kernel_ticks++;

    if (thread_mlfqs)
    {
        if (t != idle_thread)
            t->recent_cpu = ADD_FP_INT(t->recent_cpu, 1);
      
        if (timer_ticks () % TIMER_FREQ == 0)
        {
            thread_update_load_avg ();
            thread_recalc_recent_cpu ();
        }
    
        if (timer_ticks () % 4 == 0)
        {
            thread_recalc_priority ();
        }
    }
    
    if (++thread_ticks >= TIME_SLICE)
        intr_yield_on_return();
}

void thread_print_stats(void)
{
    printf("Thread: %lld idle ticks, %lld kernel ticks, %lld user ticks\n",
           idle_ticks, kernel_ticks, user_ticks);
}

tid_t thread_create(const char *name, int priority,
                    thread_func *function, void *aux)
{
    struct thread *t;
    struct kernel_thread_frame *kf;
    struct switch_entry_frame *ef;
    struct switch_threads_frame *sf;
    tid_t tid;

    ASSERT(function != NULL);

    t = palloc_get_page(PAL_ZERO);
    if (t == NULL)
        return TID_ERROR;

    init_thread(t, name, priority);
    tid = t->tid = allocate_tid();

    if (thread_mlfqs)
    {
        t->nice = thread_current ()->nice;
        t->recent_cpu = thread_current ()->recent_cpu;
        thread_update_priority (t);
    }

    kf = alloc_frame(t, sizeof *kf);
    kf->eip = NULL;
    kf->function = function;
    kf->aux = aux;

    ef = alloc_frame(t, sizeof *ef);
    ef->eip = (void (*)(void))kernel_thread;

    sf = alloc_frame(t, sizeof *sf);
    sf->eip = switch_entry;
    sf->ebp = 0;

    thread_unblock(t);

    if (!thread_mlfqs)
        thread_yield_to_higher_priority ();
    else
    {
        if (t->priority > thread_current ()->priority)
            thread_yield ();
    }

    return tid;
}

void thread_block(void)
{
    ASSERT(!intr_context());
    ASSERT(intr_get_level() == INTR_OFF);

    thread_current()->status = THREAD_BLOCKED;
    schedule();
}

void thread_unblock(struct thread *t)
{
    enum intr_level old_level;

    ASSERT(is_thread(t));

    old_level = intr_disable();
    ASSERT(t->status == THREAD_BLOCKED);

    if (thread_prior_aging)
        t->ready_tick = timer_ticks ();

    list_insert_ordered (&ready_list, &t->elem, thread_priority_compare, NULL);
    t->status = THREAD_READY;
    intr_set_level(old_level);
}

const char *
thread_name(void)
{
    return thread_current()->name;
}

struct thread *
thread_current(void)
{
    struct thread *t = running_thread();

    ASSERT(is_thread(t));
    ASSERT(t->status == THREAD_RUNNING);

    return t;
}

tid_t thread_tid(void)
{
    return thread_current()->tid;
}

void thread_exit(void)
{
    ASSERT(!intr_context());

#ifdef USERPROG
    process_exit();
#endif

    intr_disable();
    list_remove(&thread_current()->allelem);
    thread_current()->status = THREAD_DYING;
    schedule();
    NOT_REACHED();
}

void thread_yield(void)
{
    struct thread *cur = thread_current();
    enum intr_level old_level;

    ASSERT(!intr_context());

    old_level = intr_disable();
    if (cur != idle_thread) 
    {
        if (thread_prior_aging)
            cur->ready_tick = timer_ticks ();
      
        list_insert_ordered (&ready_list, &cur->elem, thread_priority_compare, NULL);
    }
    cur->status = THREAD_READY;
    schedule();
    intr_set_level(old_level);
}

void thread_foreach(thread_action_func *func, void *aux)
{
    struct list_elem *e;

    ASSERT(intr_get_level() == INTR_OFF);

    for (e = list_begin(&all_list); e != list_end(&all_list);
         e = list_next(e))
    {
        struct thread *t = list_entry(e, struct thread, allelem);
        func(t, aux);
    }
}

void thread_set_priority(int new_priority)
{
    if (thread_mlfqs)
        return;
    thread_current()->priority = new_priority;
    thread_current ()->original_priority = new_priority;
    thread_yield_to_higher_priority ();
}

int thread_get_priority(void)
{
    return thread_current()->priority;
}

void
thread_set_nice (int nice) 
{
    struct thread *cur = thread_current ();
    cur->nice = nice;
  
    if (thread_mlfqs)
    {
        thread_update_priority (cur);
        thread_yield_to_higher_priority ();
    }
}

int
thread_get_nice (void) 
{
    return thread_current ()->nice;
}

int
thread_get_load_avg (void) 
{
    return TO_INT_ROUND(MUL_FP_INT(load_avg, 100));
}

int
thread_get_recent_cpu (void) 
{
    struct thread *cur = thread_current ();
    return TO_INT_ROUND(MUL_FP_INT(cur->recent_cpu, 100));
}

static void
idle(void *idle_started_ UNUSED)
{
    struct semaphore *idle_started = idle_started_;
    idle_thread = thread_current();
    sema_up(idle_started);

    for (;;)
    {
        intr_disable();
        thread_block();

        asm volatile("sti; hlt"
                     :
                     :
                     : "memory");
    }
}

static void
kernel_thread(thread_func *function, void *aux)
{
    ASSERT(function != NULL);

    intr_enable();
    function(aux);
    thread_exit();
}

struct thread *
running_thread(void)
{
    uint32_t *esp;

    asm("mov %%esp, %0"
        : "=g"(esp));
    return pg_round_down(esp);
}

static bool
is_thread(struct thread *t)
{
    return t != NULL && t->magic == THREAD_MAGIC;
}

static void
init_thread(struct thread *t, const char *name, int priority)
{
    enum intr_level old_level;
#ifdef USERPROG
    int i;
#endif

    ASSERT(t != NULL);
    ASSERT(PRI_MIN <= priority && priority <= PRI_MAX);
    ASSERT(name != NULL);

    memset(t, 0, sizeof *t);
    t->status = THREAD_BLOCKED;
    strlcpy(t->name, name, sizeof t->name);
    t->stack = (uint8_t *)t + PGSIZE;
    t->priority = priority;

    t->original_priority = priority;
    t->ready_tick = 0;

    t->nice = 0;
    t->recent_cpu = 0;

    t->magic = THREAD_MAGIC;

    old_level = intr_disable();
    list_push_back(&all_list, &t->allelem);
    intr_set_level(old_level);
    
#ifdef USERPROG
    sema_init(&(t->child_lock), 0);
    sema_init(&(t->remove_lock), 0);
    list_init(&(t->children_threads));
    for (i = 0; i < 128; i++) {
        t->fd_table[i] = NULL;
    }
    t->next_fd = 2;
    t->executable = NULL;
    
    sema_init(&(t->load_lock), 0);
    t->load_success = false;
    
#ifdef VM
    /* VM initialization for non-initial threads.
       Initial thread's VM is initialized in thread_init_vm(). */
    if (t != initial_thread) {
        sup_page_table_init(&t->sup_page_table);
        list_init(&t->mmap_list);
        t->next_mapid = 1;
    }
#endif
    
    if (t != initial_thread) {
        list_push_back(&(running_thread()->children_threads), &(t->child_elemental));
    }
#endif
}

static void *
alloc_frame(struct thread *t, size_t size)
{
    ASSERT(is_thread(t));
    ASSERT(size % sizeof(uint32_t) == 0);

    t->stack -= size;
    return t->stack;
}

static struct thread *
next_thread_to_run(void)
{
    if (list_empty(&ready_list))
        return idle_thread;
    else
        return list_entry(list_pop_front(&ready_list), struct thread, elem);
}

void thread_schedule_tail(struct thread *prev)
{
    struct thread *cur = running_thread();

    ASSERT(intr_get_level() == INTR_OFF);

    cur->status = THREAD_RUNNING;

    thread_ticks = 0;

#ifdef USERPROG
    process_activate();
#endif

    if (prev != NULL && prev->status == THREAD_DYING && prev != initial_thread)
    {
        ASSERT(prev != cur);
        palloc_free_page(prev);
    }
}

static void
schedule(void)
{
    struct thread *cur = running_thread();
    struct thread *next = next_thread_to_run();
    struct thread *prev = NULL;

    ASSERT(intr_get_level() == INTR_OFF);
    ASSERT(cur->status != THREAD_RUNNING);
    ASSERT(is_thread(next));

    if (cur != next)
        prev = switch_threads(cur, next);
    thread_schedule_tail(prev);
}

static tid_t
allocate_tid(void)
{
    static tid_t next_tid = 1;
    tid_t tid;

    lock_acquire(&tid_lock);
    tid = next_tid++;
    lock_release(&tid_lock);

    return tid;
}

uint32_t thread_stack_ofs = offsetof(struct thread, stack);

struct thread *thread_get_by_tid(tid_t tid)
{
    struct list_elem *e;
    
    for (e = list_begin(&all_list); e != list_end(&all_list); e = list_next(e))
    {
        struct thread *t = list_entry(e, struct thread, allelem);
        if (t->tid == tid)
            return t;
    }
    return NULL;
}

void
thread_sleep (int64_t wakeup_tick)
{
    struct thread *cur = thread_current ();
    enum intr_level old_level;
    
    ASSERT (!intr_context ());
    
    old_level = intr_disable ();
    
    if (cur != idle_thread) 
    {
        cur->wakeup_tick = wakeup_tick;
        list_push_back (&sleep_list, &cur->sleep_elem);
        thread_block ();
    }
    
    intr_set_level (old_level);
}

void
thread_wakeup (int64_t current_tick)
{
    struct list_elem *e;
    
    e = list_begin (&sleep_list);
    
    while (e != list_end (&sleep_list))
    {
        struct thread *t = list_entry (e, struct thread, sleep_elem);
        
        if (t->wakeup_tick <= current_tick)
        {
            e = list_remove (e);
            thread_unblock (t);
        }
        else
        {
            e = list_next (e);
        }
    }
}

extern bool
thread_priority_compare (const struct list_elem *a, const struct list_elem *b, void *aux UNUSED)
{
    struct thread *thread_a = list_entry (a, struct thread, elem);
    struct thread *thread_b = list_entry (b, struct thread, elem);
    
    return thread_a->priority > thread_b->priority;
}

void
thread_yield_to_higher_priority (void)
{
    /* Cannot yield in interrupt context */
    if (intr_context ())
        return;
    
    if (!list_empty (&ready_list))
    {
        struct thread *highest = list_entry (list_front (&ready_list), 
                                             struct thread, elem);
        struct thread *cur = thread_current ();
    
        if (highest->priority > cur->priority)
            thread_yield ();
    }
}

void
thread_aging (void)
{
    if (!thread_prior_aging)
        return;
    
    struct list_elem *e;
    int64_t current_tick = timer_ticks ();
  
    for (e = list_begin (&ready_list); e != list_end (&ready_list); 
         e = list_next (e))
    {
        struct thread *t = list_entry (e, struct thread, elem);
    
        int64_t wait_time = current_tick - t->ready_tick;
        int priority_boost = wait_time / 4;
    
        if (priority_boost > 0)
        {
            int new_priority = t->original_priority + priority_boost;
            if (new_priority > PRI_MAX)
                new_priority = PRI_MAX;
      
            t->priority = new_priority;
        }
    }
  
    list_sort (&ready_list, thread_priority_compare, NULL);
}

void
thread_update_priority (struct thread *t)
{
    if (t == idle_thread)
        return;
    
    int cpu_factor = TO_INT_ROUND(DIV_FP_INT(t->recent_cpu, 4));
    int nice_penalty = t->nice * 2;
    int new_priority = PRI_MAX - cpu_factor - nice_penalty;
  
    if (new_priority > PRI_MAX)
        new_priority = PRI_MAX;
    if (new_priority < PRI_MIN)
        new_priority = PRI_MIN;
    
    t->priority = new_priority;
}

void
thread_update_recent_cpu (struct thread *t)
{
    if (t == idle_thread)
        return;
    
    int numerator = MUL_FP_INT(load_avg, 2);
    int denominator = ADD_FP_INT(MUL_FP_INT(load_avg, 2), 1);
    int decay_coefficient = DIV_FP(numerator, denominator);
    int decayed_cpu = MUL_FP(decay_coefficient, t->recent_cpu);
    t->recent_cpu = ADD_FP_INT(decayed_cpu, t->nice);
}

void
thread_update_load_avg (void)
{
    int ready_threads = list_size (&ready_list);
  
    if (thread_current () != idle_thread)
        ready_threads++;
  
    int weight_59_60 = DIV_FP(TO_FP(59), TO_FP(60));
    int past_contribution = MUL_FP(weight_59_60, load_avg);
    int weight_1_60 = DIV_FP(TO_FP(1), TO_FP(60));
    int current_contribution = MUL_FP_INT(weight_1_60, ready_threads);
    load_avg = FP_ADD(past_contribution, current_contribution);
}

void
thread_recalc_priority (void)
{
    struct list_elem *e;
  
    for (e = list_begin (&all_list); e != list_end (&all_list); e = list_next (e))
    {
        struct thread *t = list_entry (e, struct thread, allelem);
        thread_update_priority (t);
    }
  
    list_sort (&ready_list, thread_priority_compare, NULL);
}

void
thread_recalc_recent_cpu (void)
{
    struct list_elem *e;
  
    for (e = list_begin (&all_list); e != list_end (&all_list); e = list_next (e))
    {
        struct thread *t = list_entry (e, struct thread, allelem);
        thread_update_recent_cpu (t);
    }
}