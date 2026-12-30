/* Kernel processes, preempted by the timer. They share one address space;
 * separate user-space memory is not built yet. */
#include "sys.h"
#define STK 16384
Proc procs[NPROC];
static uint8_t stacks[NPROC][STK] __attribute__((aligned(16)));
static int cur, next_pid = 2;

void proc_init(void) {
    procs[0] = (Proc){ .pid = 1, .state = 1, .uid = 1000, .name = "shell" };
}
uint64_t sched(uint64_t sp) {       /* called from the timer interrupt */
    procs[cur].sp = sp;
    procs[cur].ticks++;
    for (int i = 1; i <= NPROC; i++) {
        int n = (cur + i) % NPROC;
        if (procs[n].state == 1) { cur = n; break; }
    }
    return procs[cur].sp;
}
static void task_entry(Proc *p) {
    if (p->ms) {                    /* sleep: wait out the time */
        uint64_t end = arch_ticks() + p->ms * B->tsc_per_ms;
        while (arch_ticks() < end) __asm__ volatile("hlt");
    } else for (;;) p->work++;      /* spin: stay busy until killed */
    p->state = 0;
    for (;;) __asm__ volatile("hlt");
}
int proc_start(const char *name, uint64_t ms, int uid) {
    for (int i = 1; i < NPROC; i++) if (!procs[i].state) {
        Proc *p = &procs[i];
        memset(p, 0, sizeof *p);
        p->pid = next_pid++; p->ms = ms; p->uid = uid;
        for (int j = 0; j < 15 && name[j]; j++) p->name[j] = name[j];
        p->sp = arch_new_stack(stacks[i] + STK, task_entry, p);
        p->state = 1;
        return p->pid;
    }
    return -1;
}
