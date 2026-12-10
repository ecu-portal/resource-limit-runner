/* quick.c - a well behaved program: prints a line and exits with the status
 * given as its first argument (default 0). */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    int status = (argc > 1) ? atoi(argv[1]) : 0;
    printf("quick: hello from a well behaved program\n");
    if (status != 0) {
        fprintf(stderr, "quick: exiting with status %d on purpose\n", status);
    }
    return status;
}
