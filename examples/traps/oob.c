/* Writes far outside linear memory. iwasm must report a trap, not crash. */
#include <stdint.h>
#include <stdio.h>

int
main(void)
{
    volatile uint32_t *p = (volatile uint32_t *)0x7ffffff0u;

    puts("before");
    fflush(stdout);
    *p = 1;
    puts("after");
    return 0;
}
