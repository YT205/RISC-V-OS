#include "syscall.h"
#include "string.h"
#include "shell.h"

void main(int argc, char *argv[])
{
    int i;

    if (argc < 2) {
        printf("usage: rm <file> [file ...]\n");
        return;
    }

    for (i = 1; i < argc; i++) {
        if (_fsdelete(argv[i]) < 0) {
            printf("rm: cannot remove %s\n", argv[i]);
        }
    }

    return;
}
