/* Unbounded recursion through a function pointer, so that neither clang nor
   wamrc can turn it into a loop. iwasm must report a stack overflow. */
#include <stdio.h>

int
rec(int n);
int (*volatile fp)(int) = rec;

__attribute__((noinline)) int
rec(int n)
{
    return fp(n + 1) + 1;
}

int
main(void)
{
    puts("recursing");
    fflush(stdout);
    printf("%d\n", rec(0));
    return 0;
}
