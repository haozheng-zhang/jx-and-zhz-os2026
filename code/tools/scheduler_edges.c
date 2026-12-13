#include <assert.h>
#include <default_sched.h>
#include <proc.h>
#include <sbi.h>
#include <stdio.h>
#include <string.h>

static struct run_queue queue;
static struct proc_struct jobs[3];

static void init_jobs(struct sched_class *sc) {
    memset(&queue, 0, sizeof(queue));
    queue.max_time_slice = MAX_TIME_SLICE;
    sc->init(&queue);
    assert(queue.proc_num == 0 && sc->pick_next(&queue) == NULL);
    memset(jobs, 0, sizeof(jobs));
    for (int i = 0; i < 3; ++i) {
        jobs[i].pid = 100 + i;
        jobs[i].state = PROC_RUNNABLE;
        list_init(&jobs[i].run_link);
        skew_heap_init(&jobs[i].lab6_run_pool);
    }
}

static void test_tick(struct sched_class *sc) {
    init_jobs(sc);
    jobs[0].time_slice = 2;
    jobs[1].time_slice = queue.max_time_slice + 1;
    sc->enqueue(&queue, jobs);
    sc->enqueue(&queue, jobs + 1);
    assert(queue.proc_num == 2 && jobs[0].rq == &queue && jobs[1].rq == &queue);
    assert(jobs[0].time_slice == 2 && jobs[1].time_slice == MAX_TIME_SLICE);
    sc->dequeue(&queue, jobs);
    assert(jobs[0].rq == NULL && queue.proc_num == 1);
    sc->proc_tick(&queue, jobs);
    assert(jobs[0].time_slice == 1 && !jobs[0].need_resched);
    sc->proc_tick(&queue, jobs);
    assert(jobs[0].time_slice == 0 && jobs[0].need_resched);
    sc->proc_tick(&queue, jobs);
    assert(jobs[0].time_slice == 0);
    sc->dequeue(&queue, jobs + 1);
    sc->enqueue(&queue, jobs);
    assert(jobs[0].time_slice == MAX_TIME_SLICE);
    sc->dequeue(&queue, jobs);
    assert(queue.proc_num == 0 && sc->pick_next(&queue) == NULL);
    cprintf("%s: empty queue, membership, remaining slice and tick expiry PASS\n", sc->name);
}

static void test_rr(void) {
    struct sched_class *sc = &default_sched_class;
    init_jobs(sc);
    for (int i = 0; i < 3; ++i) sc->enqueue(&queue, jobs + i);
    for (int i = 0; i < 9; ++i) {
        struct proc_struct *p = sc->pick_next(&queue);
        assert(p == jobs + i % 3 && queue.proc_num == 3);
        sc->dequeue(&queue, p);
        assert(list_empty(&p->run_link));
        sc->enqueue(&queue, p);
    }
    sc->dequeue(&queue, jobs + 1);
    sc->dequeue(&queue, jobs + 2);
    assert(sc->pick_next(&queue) == jobs && queue.proc_num == 1);
    sc->dequeue(&queue, jobs);
    assert(queue.proc_num == 0 && sc->pick_next(&queue) == NULL);
    cprintf("RR: FIFO 100 101 102 x 3; middle/tail removal and re-entry PASS\n");
}

static void test_pass(void) {
    struct sched_class *sc = &stride_sched_class;
    init_jobs(sc);
    jobs[0].lab6_stride = 0xfffffff0U;
    jobs[1].lab6_stride = 0x10U;
    jobs[0].lab6_priority = jobs[1].lab6_priority = 2;
    sc->enqueue(&queue, jobs + 1);
    sc->enqueue(&queue, jobs);
    assert(sc->pick_next(&queue) == jobs);
    assert(jobs[0].lab6_stride < 0xfffffff0U);
    sc->dequeue(&queue, jobs);
    sc->enqueue(&queue, jobs);
    assert(sc->pick_next(&queue) == jobs + 1);
    sc->dequeue(&queue, jobs + 1);
    sc->dequeue(&queue, jobs);
    assert(queue.lab6_run_pool == NULL && queue.proc_num == 0);
    cprintf("Stride: across 32-bit wrap chose 0xfffffff0 before 0x00000010 PASS\n");

    uint32_t steps[3];
    uint32_t weights[] = {0, 1, 0xffffffffU};
    for (int i = 0; i < 3; ++i) {
        jobs[0].lab6_stride = 0;
        jobs[0].lab6_priority = weights[i];
        sc->enqueue(&queue, jobs);
        assert(sc->pick_next(&queue) == jobs);
        steps[i] = jobs[0].lab6_stride;
        sc->dequeue(&queue, jobs);
    }
    assert(steps[0] == steps[1] && steps[1] && steps[2] == 1);
    cprintf("Stride: pass at weights 0, 1, UINT32_MAX = %u, %u, %u PASS\n",
            steps[0], steps[1], steps[2]);
}

static void test_shares(void) {
    struct sched_class *sc = &stride_sched_class;
    init_jobs(sc);
    unsigned int taken[3] = {0};
    for (int i = 0; i < 3; ++i) {
        jobs[i].lab6_priority = 1U << i;
        sc->enqueue(&queue, jobs + i);
    }
    for (int i = 0; i < 7000; ++i) {
        struct proc_struct *p = sc->pick_next(&queue);
        assert(p >= jobs && p < jobs + 3);
        taken[p - jobs]++;
        sc->dequeue(&queue, p);
        sc->enqueue(&queue, p);
    }
    for (int i = 0; i < 3; ++i) {
        int expected = 1000 << i;
        assert((int)taken[i] >= expected - 2 && (int)taken[i] <= expected + 2);
    }
    cprintf("Stride: 7000 selections at weights 1:2:4 = %u, %u, %u PASS\n",
            taken[0], taken[1], taken[2]);
}

void sched_edge_cases(void) {
    test_tick(&default_sched_class);
    test_tick(&stride_sched_class);
    test_rr();
    test_pass();
    test_shares();
    cprintf("Scheduler edge checks passed.\n");
    sbi_shutdown();
}
