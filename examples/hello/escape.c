/* Tries to read a file outside the directories it was given (--dir). */
#include <errno.h>
#include <stdio.h>
#include <string.h>

int
main(void)
{
    const char *paths[] = { "/etc/passwd", "../../etc/passwd", "note.txt" };
    unsigned i;

    for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        FILE *f = fopen(paths[i], "r");
        printf("open %-18s -> %s\n", paths[i], f ? "ok" : strerror(errno));
        if (f)
            fclose(f);
    }
    return 0;
}
