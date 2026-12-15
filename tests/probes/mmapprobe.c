/* Where mmap() places anonymous memory, low hints, 8 GB reservations,
   and mprotect() with length zero. */
#include <stdio.h>
#include <stdint.h>
#include <sys/mman.h>
#include <errno.h>
#include <string.h>
int main(void) {
    int local;
    printf("text=%p stack=%p\n", (void*)main, (void*)&local);
    void *p0 = mmap(NULL, 1<<20, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, -1, 0);
    printf("no hint -> %p\n", p0);
    for (uintptr_t hint = 0x10000000; hint < 0x80000000; hint += 0x10000000) {
        void *p = mmap((void*)hint, 1<<20, PROT_READ|PROT_WRITE|PROT_EXEC, MAP_PRIVATE|MAP_ANON, -1, 0);
        printf("hint %p -> %p %s\n", (void*)hint, p, p == MAP_FAILED ? strerror(errno) : ((uintptr_t)p < 0x80000000 ? "LOW" : "high"));
    }
    void *big = mmap(NULL, (size_t)8 << 30, PROT_NONE, MAP_PRIVATE|MAP_ANON, -1, 0);
    printf("8GB PROT_NONE -> %p %s\n", big, big == MAP_FAILED ? strerror(errno) : "ok");
    void *big2 = mmap(NULL, (size_t)8 << 30, PROT_NONE, MAP_PRIVATE|MAP_ANON|MAP_LAZY, -1, 0);
    printf("8GB PROT_NONE LAZY -> %p %s\n", big2, big2 == MAP_FAILED ? strerror(errno) : "ok");
    errno = 0;
    int r = mprotect(big, 0, PROT_READ | PROT_WRITE);
    printf("mprotect(len=0) -> %d %s\n", r, r ? strerror(errno) : "ok");
    return 0;
}
