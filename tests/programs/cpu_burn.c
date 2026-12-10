/* cpu_burn.c - burns CPU until the kernel stops it. Used by the tests to
 * trigger RLIMIT_CPU. Output is unbuffered so it survives a kill. */
#include <stdio.h>

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("cpu_burn: spinning\n");
    volatile unsigned long counter = 0;
    for (;;) {
        counter++;
    }
    return 0; /* not reached */
}
