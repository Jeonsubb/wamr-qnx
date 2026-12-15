/* Does MAP_BELOW give memory below 2 GB without a hint loop? */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
int main(void) {
    uintptr_t limit = 0x80000000u;
    int i;
    for (i = 0; i < 6; i++) {
        size_t size = (size_t)(i < 3 ? 1 : 64) << 20;
        void *p = mmap((void *)limit, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANON | MAP_BELOW, -1, 0);
        printf("MAP_BELOW %p, %zu MB -> %p %s\n", (void *)limit, size >> 20, p,
               p == MAP_FAILED ? strerror(errno)
               : ((uintptr_t)p + size <= limit ? "below" : "NOT below"));
    }
    void *q = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_BELOW, -1, 0);
    printf("MAP_BELOW with NULL hint -> %p %s\n", q, q == MAP_FAILED ? strerror(errno) : "");
    return 0;
}
