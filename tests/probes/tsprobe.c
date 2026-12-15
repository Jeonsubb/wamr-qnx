/* Timestamp granularity: set times with futimens(), read them back. */
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
int main(int argc, char **argv) {
    const char *p = argc > 1 ? argv[1] : "tsprobe.tmp";
    int fd = open(p, O_CREAT | O_RDWR, 0644);
    struct timespec ts[2] = { {1000, 123456789}, {2000, 987654321} };
    int r = futimens(fd, ts);
    struct stat st; fstat(fd, &st);
    printf("%s: futimens=%d atime=%lld.%09ld mtime=%lld.%09ld\n", p, r, (long long)st.st_atim.tv_sec, (long)st.st_atim.tv_nsec, (long long)st.st_mtim.tv_sec, (long)st.st_mtim.tv_nsec);
    close(fd); unlink(p); return 0;
}
