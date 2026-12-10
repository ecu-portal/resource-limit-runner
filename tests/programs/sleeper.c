/* sleeper.c - sleeps for N seconds (default one hour) without using CPU.
 * Used by the tests to trigger the runner's wall-clock guard. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    unsigned seconds = (argc > 1) ? (unsigned)atoi(argv[1]) : 3600u;
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("sleeper: sleeping for %u s\n", seconds);
    sleep(seconds);
    printf("sleeper: woke up normally\n");
    return 0;
}
