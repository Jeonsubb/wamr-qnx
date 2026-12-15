/* Smallest WASI program used in the README: stdio, clock and file I/O. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int
main(int argc, char **argv)
{
    char buf[64];
    struct timespec ts;
    FILE *f;

    (void)argv;
    clock_gettime(CLOCK_REALTIME, &ts);
    printf("Hello from WebAssembly on QNX! argc=%d time=%lld\n", argc,
           (long long)ts.tv_sec);

    f = fopen("hello.txt", "w");
    if (!f) {
        perror("fopen");
        return 1;
    }
    fprintf(f, "written by wasm\n");
    fclose(f);

    f = fopen("hello.txt", "r");
    if (!f || !fgets(buf, sizeof buf, f)) {
        perror("read back");
        return 1;
    }
    fclose(f);
    printf("read back: %s", buf);
    return 0;
}
