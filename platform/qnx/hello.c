#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    if (puts("SyncPlay QNX hello") == EOF || fflush(stdout) == EOF) {
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
