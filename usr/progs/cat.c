#include "syscall.h"
#include "string.h"
#include "shell.h"

#define BUFSZ 512

int main(int argc, char **argv)
{
    int fd;
    char buf[BUFSZ];
    long n;

    if (argc < 2) {
        fd = STDIN;
    } else {
        fd = _open(-1, argv[1]);
        if (fd < 0) {
            printf("cat: cannot open %s\n", argv[1]);
            return 1;
        }
    }

    while ((n = _read(fd, buf, BUFSZ)) > 0) {
        _write(STDOUT, buf, n);
    }

    if (argc >= 2)
        _close(fd);

    return 0;
}
