#include "syscall.h"
#include "string.h"
#include "shell.h"

void main(int argc, char *argv[])
{
    int i;
    
    if (argc < 2) {
        printf("usage: touch <file> [file ...]\n");
        return;
    }

    for (i = 1; i < argc; i++) {
        if (_fscreate(argv[i]) < 0) {
            printf("touch: failed for %s\n", argv[i]);
            return;
        }
    }

    return;
}
