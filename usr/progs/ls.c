#include "syscall.h"
#include "string.h"
#include "shell.h"

#define BUFSIZE 1024
#define MAXARGS 8

void main(int argc, char *argv[])
{
    char buf[BUFSIZE];
    // char *args[MAXARGS + 1];
    // int argcount;
    
    int fd = _open(-1, argv[1]);
    // printf("fd is %d\n", fd);
    long long read_bytes = _read(fd, buf, BUFSIZE);
    if (read_bytes < 0) {
        printf("ls: cannot read directory %s\n", argv[1]);
        return;
    }
    while(read_bytes > 0) {
        for(int i = 0; i < read_bytes; i++){
            printf("%c", buf[i]);
        }
        printf("\n");
        read_bytes = _read(fd, buf, BUFSIZE);
    }
    _close(fd);

    return;
}
