/* fd_hog.c - opens descriptors until the process hits RLIMIT_NOFILE.
 *
 * After the last successful open() the program keeps the descriptors for a
 * short while so a supervisor sampling /proc can observe the full table.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    int opened = 0;
    int fd = -1;
    while ((fd = open("/dev/null", O_RDONLY)) >= 0) {
        opened++;
    }
    int failure = errno;
    printf("fd_hog: opened %d descriptors, next open failed: %s\n", opened, strerror(failure));
    struct timespec pause = { 0, 200 * 1000 * 1000 }; /* 200 ms */
    nanosleep(&pause, NULL); /* hold the full table so it can be observed */
    return 1;
}
