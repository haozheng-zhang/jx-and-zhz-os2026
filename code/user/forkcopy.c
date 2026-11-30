#include <stdio.h>
#include <ulib.h>

static volatile int data = 11;
static volatile int bss;

int main(void)
{
    volatile int stack = 31;
    bss = 21;
    int parent = getpid();
    int pid = fork();
    assert(pid >= 0);
    if (pid == 0)
    {
        assert(getpid() != parent && data == 11 && bss == 21 && stack == 31);
        data = 12;
        bss = 22;
        stack = 32;
        cprintf("child %d: data=%d bss=%d stack=%d\n", getpid(), data, bss, stack);
        exit(42);
    }
    int status;
    assert(waitpid(pid, &status) == 0 && status == 42);
    assert(data == 11 && bss == 21 && stack == 31);
    cprintf("parent %d: data=%d bss=%d stack=%d, exit=%d\n", parent, data, bss, stack, status);
    cprintf("forkcopy pass.\n");
    return 0;
}
