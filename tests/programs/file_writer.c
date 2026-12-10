/* file_writer.c - writes to a file until the kernel stops it.
 *
 * With RLIMIT_FSIZE in place the process receives SIGXFSZ when it tries to
 * grow the file past the limit.
 */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "/tmp/rlrun_file_writer.bin";
    setvbuf(stdout, NULL, _IONBF, 0);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        perror("file_writer: open");
        return 1;
    }
    char block[4096];
    memset(block, 'x', sizeof block);
    long long written = 0;
    for (;;) {
        ssize_t n = write(fd, block, sizeof block);
        if (n <= 0) {
            printf("file_writer: write stopped after %lld bytes\n", written);
            return 1;
        }
        written += n;
    }
}
