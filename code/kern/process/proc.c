#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>
#include <sbi.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

//lab6 function1-1 2413790 update alloc_proc
static void forkret(void);
static int get_pid(void);
static void hash_proc(struct proc_struct *proc);
static int setup_kstack(struct proc_struct *proc);
static void put_kstack(struct proc_struct *proc);

static int init_main(void *arg);


static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(*proc));
    if (proc != NULL)
    {
        // A new process has no children, siblings or wait event.
        memset(proc, 0, sizeof(*proc));
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->pgdir = boot_pgdir_pa;
        list_init(&proc->list_link);
        list_init(&proc->hash_link);
        proc->rq = NULL;
        list_init(&proc->run_link);
        proc->time_slice = 0;
        skew_heap_init(&proc->lab6_run_pool);
        proc->lab6_stride = 0;
        proc->lab6_priority = 1;
    }
    return proc;
}

static void
copy_thread(struct proc_struct *proc, uintptr_t stack, struct trapframe *tf)
{
    uintptr_t stack_top = proc->kstack + KSTACKSIZE;
    proc->tf = (struct trapframe *)(stack_top - sizeof(*tf));
    *proc->tf = *tf;
    proc->tf->gpr.a0 = 0;
    proc->tf->gpr.sp = stack == 0 ? (uintptr_t)proc->tf : stack;
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)proc->tf;
}

//lab5 function2 2410250 update kernel_thread
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(tf));
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;
    tf.epc = (uintptr_t)kernel_thread_entry;
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}

void proc_init(void)
{
    static const char idle_name[PROC_NAME_LEN + 1] = "idle";
    static const char init_name[PROC_NAME_LEN + 1] = "init";

    list_init(&proc_list);
    for (size_t i = 0; i < HASH_LIST_SIZE; i++)
    {
        list_init(&hash_list[i]);
    }

    idleproc = alloc_proc();
    if (idleproc == NULL)
    {
        panic("cannot allocate idleproc");
    }
    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, idle_name);
    nr_process++;
    current = idleproc;

    int pid = kernel_thread(init_main, NULL, 0);
    if (pid < 0)
    {
        panic("cannot create initproc: %e", pid);
    }
    initproc = find_proc(pid);
    assert(initproc != NULL);
    set_proc_name(initproc, init_name);
}

void cpu_idle(void)
{
    while (1)
    {
        if (current->need_resched)
        {
            schedule();
        }
    }
}

static void
activate_pgdir(uintptr_t pgdir_pa)
{
    write_csr(satp, ((uintptr_t)SATP_MODE_SV39 << 60) | (pgdir_pa >> RISCV_PGSHIFT));
    flush_tlb();
}

void proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        local_intr_save(intr_flag);
        struct proc_struct *prev = current;
        current = proc;
        activate_pgdir(proc->pgdir);
        switch_to(&prev->context, &proc->context);
        local_intr_restore(intr_flag);
    }
}

// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return memcpy(proc->name, name, PROC_NAME_LEN);
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}



// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}


// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}

// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}

//lab5 function3 2410250 update copy_mm
static int
copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    struct mm_struct *mm = current->mm;
    if (mm == NULL)
    {
        return 0;
    }
    if (!(clone_flags & CLONE_VM))
    {
        struct mm_struct *copy = mm_create();
        if (copy == NULL)
        {
            return -E_NO_MEM;
        }
        int ret = setup_pgdir(copy);
        if (ret != 0)
        {
            mm_destroy(copy);
            return ret;
        }
        lock_mm(mm);
        ret = dup_mmap(copy, mm);
        unlock_mm(mm);
        if (ret != 0)
        {
            exit_mmap(copy);
            put_pgdir(copy);
            mm_destroy(copy);
            return ret;
        }
        mm = copy;
    }
    mm_count_inc(mm);
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);
    return 0;
}



//lab5 function2 2410250

// Load one PT_LOAD segment into freshly zeroed pages so padding and BSS are clean.
static int
load_segment(struct mm_struct *mm, const unsigned char *binary, const struct proghdr *ph)
{
    uint32_t flags = 0, perm = PTE_U;
    if (ph->p_flags & ELF_PF_R) { flags |= VM_READ; perm |= PTE_R; }
    if (ph->p_flags & ELF_PF_W) { flags |= VM_READ | VM_WRITE; perm |= PTE_R | PTE_W; }
    if (ph->p_flags & ELF_PF_X) { flags |= VM_EXEC; perm |= PTE_X; }
    if (flags == 0) return -E_INVAL_ELF;

    int ret = mm_map(mm, ph->p_va, ph->p_memsz, flags, NULL);
    if (ret != 0) return ret;
    uintptr_t file_end = ph->p_va + ph->p_filesz, end = ph->p_va + ph->p_memsz;
    for (uintptr_t va = ROUNDDOWN(ph->p_va, PGSIZE); va < end; va += PGSIZE) {
        struct Page *page = pgdir_alloc_page(mm->pgdir, va, perm);
        if (page == NULL) return -E_NO_MEM;
        unsigned char *dst = page2kva(page);
        memset(dst, 0, PGSIZE);
        uintptr_t start = va < ph->p_va ? ph->p_va : va;
        uintptr_t stop = va + PGSIZE < file_end ? va + PGSIZE : file_end;
        if (start < stop) {
            memcpy(dst + (start - va), binary + ph->p_offset + (start - ph->p_va), stop - start);
        }
    }
    return 0;
}

static int
load_icode(unsigned char *binary, size_t size)
{
    struct elfhdr eh;
    if (size < sizeof(eh)) return -E_INVAL_ELF;
    memcpy(&eh, binary, sizeof(eh));
    if (eh.e_magic != ELF_MAGIC || eh.e_elf[0] != 2 || eh.e_elf[1] != 1 ||
        eh.e_machine != 243 || eh.e_type != 2 || eh.e_phentsize != sizeof(struct proghdr) ||
        eh.e_phoff > size || eh.e_phnum > (size - eh.e_phoff) / sizeof(struct proghdr)) {
        return -E_INVAL_ELF;
    }

    struct mm_struct *mm = mm_create();
    if (mm == NULL) return -E_NO_MEM;
    int ret = setup_pgdir(mm);
    if (ret != 0) {
        mm_destroy(mm);
        return ret;
    }

    uintptr_t previous_end = USERBASE, stack_base = USTACKTOP - USTACKSIZE;
    bool has_entry = 0;
    for (size_t i = 0; i < eh.e_phnum; ++i) {
        struct proghdr ph;
        memcpy(&ph, binary + eh.e_phoff + i * sizeof(ph), sizeof(ph));
        if (ph.p_type != ELF_PT_LOAD) continue;
        if (ph.p_filesz > ph.p_memsz || ph.p_offset > size || ph.p_filesz > size - ph.p_offset) {
            ret = -E_INVAL_ELF;
            goto fail;
        }
        if (ph.p_memsz == 0) continue;
        // The lab linker emits ordered segments with separate page permissions.
        if (ph.p_va < previous_end || ph.p_va >= stack_base || ph.p_memsz > stack_base - ph.p_va) {
            ret = -E_INVAL_ELF;
            goto fail;
        }
        previous_end = ROUNDUP(ph.p_va + ph.p_memsz, PGSIZE);
        if ((ph.p_flags & ELF_PF_X) && eh.e_entry >= ph.p_va && eh.e_entry < ph.p_va + ph.p_memsz) {
            has_entry = 1;
        }
        ret = load_segment(mm, binary, &ph);
        if (ret != 0) goto fail;
    }
    if (!has_entry) {
        ret = -E_INVAL_ELF;
        goto fail;
    }

    ret = mm_map(mm, stack_base, USTACKSIZE, VM_READ | VM_WRITE | VM_STACK, NULL);
    if (ret != 0) goto fail;
    // Keep the lowest stack page unmapped as a guard.
    for (uintptr_t va = stack_base + PGSIZE; va < USTACKTOP; va += PGSIZE) {
        struct Page *page = pgdir_alloc_page(mm->pgdir, va, PTE_U | PTE_R | PTE_W);
        if (page == NULL) {
            ret = -E_NO_MEM;
            goto fail;
        }
        memset(page2kva(page), 0, PGSIZE);
    }

    mm_count_inc(mm);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    activate_pgdir(current->pgdir);
    // Synchronize the freshly written executable pages on this hart.
    asm volatile (".option push\n\t.option arch, +zifencei\n\tfence.i\n\t.option pop" ::: "memory");
    struct trapframe *tf = current->tf;
    memset(tf, 0, sizeof(*tf));
    tf->epc = eh.e_entry;
    tf->gpr.sp = USTACKTOP;
    tf->status = (read_csr(sstatus) | SSTATUS_SPIE) & ~(SSTATUS_SPP | SSTATUS_SIE);
    return 0;

fail:
    exit_mmap(mm);
    put_pgdir(mm);
    mm_destroy(mm);
    return ret;
}

int
do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    struct mm_struct *old = current->mm;
    char newname[PROC_NAME_LEN + 1] = {0};
    if (len > PROC_NAME_LEN) len = PROC_NAME_LEN;
    if ((len && !copy_from_user(old, newname, name, len, 0)) ||
        !user_mem_check(old, (uintptr_t)binary, size, 0)) {
        return -E_INVAL;
    }
    // An exec from U mode supplies the ELF through its old user mappings.
    struct Page *saved = NULL;
    size_t npages = 0;
    if (old != NULL) {
        npages = ROUNDUP(size, PGSIZE) / PGSIZE;
        saved = alloc_pages(npages);
        if (saved == NULL) return -E_NO_MEM;
        memcpy(page2kva(saved), binary, size);
        binary = page2kva(saved);
        current->pgdir = boot_pgdir_pa;
        activate_pgdir(current->pgdir);
        current->mm = NULL;
        if (mm_count_dec(old) == 0) {
            exit_mmap(old);
            put_pgdir(old);
            mm_destroy(old);
        }
    }
    int ret = load_icode(binary, size);
    if (saved != NULL) free_pages(saved, npages);
    if (ret != 0) {
        if (npages != 0) do_exit(ret);   // Old user instructions can no longer resume.
        return ret;
    }
    set_proc_name(current, newname);
    return 0;
}

static int
kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret != 0) return ret;
    // The kernel thread reserved this frame at the top of its kernel stack.
    intr_disable();
    forkrets(current->tf);
    panic("user entry returned");
}

int
do_wait(int pid, int *code_store)
{
    if (code_store && !user_mem_check(current->mm, (uintptr_t)code_store, sizeof(int), 1)) {
        return -E_INVAL;
    }
    for (;;) {
        bool intr_flag;
        local_intr_save(intr_flag);
        struct proc_struct *child;
        if (pid == 0) {
            child = current->cptr;
            while (child && child->state != PROC_ZOMBIE) child = child->optr;
        } else {
            child = find_proc(pid);
            if (child == NULL || child->parent != current) {
                local_intr_restore(intr_flag);
                return -E_BAD_PROC;
            }
        }
        if (child && child->state == PROC_ZOMBIE) {
            if (code_store) memcpy(code_store, &child->exit_code, sizeof(int));
            unhash_proc(child);
            remove_links(child);
            put_kstack(child);
            kfree(child);
            local_intr_restore(intr_flag);
            return 0;
        }
        if (current->cptr == NULL) {
            local_intr_restore(intr_flag);
            return -E_BAD_PROC;
        }
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();
        local_intr_restore(intr_flag);
        if (current->flags & PF_EXITING) do_exit(-E_KILLED);
    }
}


//lab5 function3 2410250
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    if (nr_process >= MAX_PROCESS)
    {
        return -E_NO_FREE_PROC;
    }

    struct proc_struct *proc = alloc_proc();
    if (proc == NULL)
    {
        return -E_NO_MEM;
    }
    proc->parent = current;

    int ret = setup_kstack(proc);
    if (ret != 0)
    {
        kfree(proc);
        return ret;
    }
    ret = copy_mm(clone_flags, proc);
    if (ret != 0)
    {
        put_kstack(proc);
        kfree(proc);
        return ret;
    }
    copy_thread(proc, stack, tf);

    bool intr_flag;
    local_intr_save(intr_flag);
    int pid = get_pid();
    proc->pid = pid;
    hash_proc(proc);
    set_links(proc);
    wakeup_proc(proc);
    local_intr_restore(intr_flag);
    return pid;
}


//lab5 function4 2410250
int do_exit(int error_code)
{
    if (current == idleproc || current == initproc)
    {
        panic("attempt to exit system process %d", current->pid);
    }

    struct mm_struct *mm = current->mm;
    if (mm != NULL)
    {
        current->pgdir = boot_pgdir_pa;
        activate_pgdir(current->pgdir);
        current->mm = NULL;
        if (mm_count_dec(mm) == 0)
        {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
    }

    bool intr_flag;
    local_intr_save(intr_flag);
    current->exit_code = error_code;
    current->state = PROC_ZOMBIE;
    if (current->parent->wait_state == WT_CHILD)
    {
        wakeup_proc(current->parent);
    }

    // Move each child to the head of init's sibling list.
    struct proc_struct *child;
    while ((child = current->cptr) != NULL)
    {
        current->cptr = child->optr;
        child->parent = initproc;
        child->yptr = NULL;
        child->optr = initproc->cptr;
        if (child->optr != NULL)
        {
            child->optr->yptr = child;
        }
        initproc->cptr = child;
        if (child->state == PROC_ZOMBIE && initproc->wait_state == WT_CHILD)
        {
            wakeup_proc(initproc);
        }
    }
    local_intr_restore(intr_flag);
    schedule();
    panic("zombie process %d resumed", current->pid);
}

int do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

int do_kill(int pid)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    struct proc_struct *proc = find_proc(pid);
    int ret = -E_INVAL;
    if (proc != NULL && proc != initproc)
    {
        ret = -E_KILLED;
        if (proc->state != PROC_ZOMBIE && !(proc->flags & PF_EXITING))
        {
            proc->flags |= PF_EXITING;
            if (proc->wait_state & WT_INTERRUPTED)
            {
                wakeup_proc(proc);
            }
            ret = 0;
        }
    }
    local_intr_restore(intr_flag);
    return ret;
}


#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)


static int
user_main(void *arg)
{
#ifdef TEST
    return KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    return KERNEL_EXECVE(priority);
#endif
}

static int
init_main(void *arg)
{
    size_t available = nr_free_pages() * PGSIZE + slob_free_bytes();
    int pid = kernel_thread(user_main, NULL, 0);
    if (pid < 0) panic("cannot start user_main: %e", pid);
    int ret;
    while ((ret = do_wait(0, NULL)) == 0) {}
    assert(ret == -E_BAD_PROC && current->cptr == NULL);
    assert(nr_process == 2 && list_next(&proc_list) == &initproc->list_link &&
           list_next(&initproc->list_link) == &proc_list);
    cprintf("all user-mode processes have quit.\n");
    assert(available == nr_free_pages() * PGSIZE + slob_free_bytes());
    cprintf("init check memory pass.\n");
    sbi_shutdown();
    panic("shutdown returned");
}
// For lab6, set the process's priority (bigger value will get more CPU time)
void lab6_set_priority(uint32_t priority)
{
    cprintf("set priority to %d\n", priority);
    if (priority == 0)
        current->lab6_priority = 1;
    else
        current->lab6_priority = priority;
}
