# Lab6 实验提示词

## 功能模块一：调度器框架准备、代码更新与理解

负责人：2413790 姜禧。

### 任务一：更新进程控制块初始化

#### [PROMPT]

在 kern/process/proc.c 中更新alloc_proc()函数，必须修改实际文件，不能仅展示代码。不修改代码中已有的接口，以工程代码为准，不引入无关代码。

#### [RELY]

使用已有的proc_struct结构体：

~~~c
struct proc_struct
{
    enum proc_state state;                  // Process state
    int pid;                                // Process ID
    int runs;                               // the running times of Proces
    uintptr_t kstack;                       // Process kernel stack
    volatile bool need_resched;             // bool value: need to be rescheduled to release CPU?
    struct proc_struct *parent;             // the parent process
    struct mm_struct *mm;                   // Process's memory management field
    struct context context;                 // Switch here to run process
    struct trapframe *tf;                   // Trap frame for current interrupt
    uintptr_t pgdir;                        // the base addr of Page Directroy Table(PDT)
    uint32_t flags;                         // Process flag
    char name[PROC_NAME_LEN + 1];           // Process name
    list_entry_t list_link;                 // Process link list
    list_entry_t hash_link;                 // Process hash list
    int exit_code;                          // exit code (be sent to parent proc)
    uint32_t wait_state;                    // waiting state
    struct proc_struct *cptr, *yptr, *optr; // relations between processes
    struct run_queue *rq;                   // running queue contains Process
    list_entry_t run_link;                  // the entry linked in run queue
    int time_slice;                         // time slice for occupying the CPU
    skew_heap_entry_t lab6_run_pool;        // For lab6 only: the entry in the run pool
    uint32_t lab6_stride;                   // For lab6 only: the current stride of the process
    uint32_t lab6_priority;                 // For lab6 only: the priority of process, set by lab6_set_priority(uint32_t)
};
~~~

原函数使用的list_init函数如下：

~~~c
list_init(list_entry_t *elm) {
    elm->prev = elm->next = elm;
}
~~~

#### [GUARANTEE]

更新alloc_proc()，成功初始化调度器使用的 rq、run_link、time_slice、lab6_run_pool、lab6_stride 和 lab6_priority 字段，使新建进程进入调度框架前具有确定的初始状态。

#### [SPECIFICATION]

##### alloc_proc()

Pre-Condition：

pro_struct结构体已经定义

Post-Condition：

- case1：分配成功时，保留原有初始化。清零后用 list_init() 初始化 run_link，用 skew_heap_init() 初始化 lab6_run_pool。令 rq 为 NULL，time_slice 和 lab6_stride 为 0，默认 lab6_priority 为 1。返回进程指针，进程尚未入队。
- case2：失败时返回 NULL，进程表和运行队列保持不变

Requirements：

不能删除或改写前序实验对其他进程控制块字段的初始化；调度字段必须与 struct proc_struct 的实际定义一致，链表节点和斜堆节点不能保留未定义内容；初始化逻辑不能提前把进程加入运行队列。

### 任务二：更新时钟中断处理

#### [PROMPT]

在 kern/trap/trap.c 中更新interrupt_handler()函数。必须修改实际文件，不能仅展示代码。不修改代码中已有的接口，以工程代码为准，不引入无关代码。

#### [RELY]

使用已有的trapframe结构体：

~~~c
struct trapframe
{
    struct pushregs gpr;
    uintptr_t status;
    uintptr_t epc;
    uintptr_t tval;
    uintptr_t cause;
};
~~~

#### [GUARANTEE]

更新interrupt_handler()函数

#### [SPECIFICATION]

##### interrupt_handler()

Pre-Condition：

正确传入已经初始化完成的tf

Post-Condition：

- case1：收到 IRQ_S_TIMER 时，调用 clock_set_next_event() 并将 ticks 加 1。若 current != NULL，用 sched_class_proc_tick(current) 替换原有的 current->need_resched = 1；若 current == NULL，跳过该调用。
- case2：遇到未识别的中断号时，输出该中断号，调用 print_trapframe(tf) 打印中断现场，然后返回。函数没有返回值。

Requirements：

在实验三已有的定时器分支中继续设置下一次时钟事件、递增时钟计数，并在 current 有效时调用统一的 sched_class_proc_tick(current)，由当前调度类决定如何处理时间片，而不是在中断处理函数中直接实现某一种调度算法。不能删除其他中断原因的处理逻辑，不能在中断处理函数中直接写死某一种调度算法；应保持时钟事件能够持续触发，并在 current 有效时调用调度框架提供的节拍接口。
