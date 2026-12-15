/*
 * Stack bounds and SIGSEGV delivery on QNX.
 *
 *   ./guardprobe      recurse until the stack runs out; the handler runs on
 *                     the alternate stack and prints the fault address, which
 *                     can be compared with __stackaddr from __tls()
 *   ./guardprobe 1    first make pages inside the thread stack PROT_NONE and
 *                     check that touching them also reaches the handler
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#include <alloca.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/storage.h>
static void handler(int sig, siginfo_t *si, void *uc) {
    char b[128]; int n = snprintf(b, sizeof b, "handler: sig=%d si_addr=%p code=%d\n", sig, si->si_addr, si->si_code);
    write(1, b, n); _exit(42);
}
static volatile int sink;
__attribute__((noinline)) static int rec(int n) { volatile char pad[512]; pad[0] = (char)n; if (sink == 12345) return n; return rec(n + 1) + pad[0]; }
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    int mode = argc > 1 ? atoi(argv[1]) : 0;   /* 0: no mprotect, 1: mprotect lowest usable page, 2: mprotect page 16 pages up */
    struct _thread_local_storage *tls = __tls();
    uint8_t *lo = (uint8_t *)tls->__stackaddr; size_t sz = tls->__stacksize, guard = tls->__guardsize;
    printf("stackaddr=%p size=%zu guard=%zu sp=%p\n", lo, sz, guard, (void *)&mode);
    stack_t ss; ss.ss_sp = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); ss.ss_size = 65536; ss.ss_flags = 0;
    printf("sigaltstack=%d\n", sigaltstack(&ss, NULL));
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = handler; sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    if (mode) {
        uint8_t *target = lo + guard + (mode == 2 ? 16 * 4096 : 0);
        /* touch down to target */
        printf("touching down to %p\n", target);
        for (;;) { volatile uint8_t *p = alloca(2048); *p = 0; if ((uint8_t *)p < target + 4096) break; }
        printf("touched\n");
        int r = mprotect(target, 4096 * (mode == 3 ? 1 : 3), PROT_NONE);
        printf("mprotect(%p)=%d errno=%d\n", target, r, errno);
    }
    printf("recursing, sp=%p\n", (void*)&sa);
    printf("result %d\n", rec(0));
    return 0;
}
