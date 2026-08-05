#include "syscall.h"
#include "string.h"
#include "shell.h"

#define BUFSZ 512

static int is_space(char c)
{
    return (c == ' '  || c == '\t' || c == '\n' ||
            c == '\r' || c == '\f' || c == '\v');
}

void main(int argc, char *argv[])
{
    int fd;
    char buf[BUFSZ];
    long n;
    long lines = 0, words = 0, bytes = 0;
    int in_word = 0;

    if (argc > 1) {
        fd = _open(-1, argv[1]);
        if (fd < 0) {
            printf("wc: cannot open %s\n", argv[1]);
            return;
        }
    } else {
        fd = STDIN;
    }

    while ((n = _read(fd, buf, BUFSZ)) > 0) {
        long i;
        bytes += n;
        for (i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n')
                lines++;
            if (is_space(c)) {
                if (in_word)
                    in_word = 0;
            } else {
                if (!in_word) {
                    in_word = 1;
                    words++;
                }
            }
        }
    }

    if (argc > 1)
        _close(fd);

    printf("%ld\t%ld\t%ld\n", lines, words, bytes);
    return;
}
