/* mem_hog.c - allocates and touches memory until allocation fails.
 *
 * With RLIMIT_AS in place malloc() returns NULL once the address space is
 * exhausted, which is the failure the runner attributes to the memory limit.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Small chunks keep the peak within a few percent of the limit, which is what
 * lets the runner attribute the failure from the outside. */
#define CHUNK (64u * 1024u)

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    size_t held = 0;
    for (;;) {
        char *block = malloc(CHUNK);
        if (block == NULL) {
            printf("mem_hog: allocation failed after %zu MiB\n", held / (1024u * 1024u));
            /* Keep the final address-space state observable for a moment: a
             * supervisor that samples /proc cannot see a process after it exits. */
            struct timespec pause = { 0, 100 * 1000 * 1000 };
            nanosleep(&pause, NULL);
            return 1;
        }
        memset(block, 0xA5, CHUNK); /* touch the pages so RSS grows too */
        held += CHUNK;
        if (held % (8u * 1024u * 1024u) == 0) {
            printf("mem_hog: holding %zu MiB\n", held / (1024u * 1024u));
        }
    }
}
