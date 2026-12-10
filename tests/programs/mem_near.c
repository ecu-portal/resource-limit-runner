/* mem_near.c - allocate a fixed amount of memory, then exit with a chosen code.
 *
 * Used by the experiment to build runs whose ground truth is known in advance:
 * the first argument sets how much memory the program really touches, the
 * second sets how it fails. That lets a run sit at 93% of its memory limit and
 * still fail for an unrelated reason, which is exactly the case a heuristic
 * attribution rule gets wrong.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: mem_near MIB EXITCODE\n");
        return 2;
    }
    long mib = strtol(argv[1], NULL, 10);
    int code = (int)strtol(argv[2], NULL, 10);
    if (mib <= 0) {
        fprintf(stderr, "mem_near: MIB must be positive\n");
        return 2;
    }
    size_t bytes = (size_t)mib * 1024u * 1024u;
    /* volatile so the allocation and the touch loop are not optimised away. */
    volatile char *block = malloc(bytes);
    if (block == NULL) {
        fprintf(stderr, "mem_near: allocation of %ld MiB failed\n", mib);
        return 3;
    }
    for (size_t i = 0; i < bytes; i += 4096u) {
        block[i] = 1;
    }
    if (block[0] != 1) {
        fprintf(stderr, "mem_near: touch failed\n");
        return 4;
    }
    free((void *)block);
    return code;
}
