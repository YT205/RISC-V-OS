#include "syscall.h"
#include "string.h"
#include "shell.h"

#define MAX_STDIN_BUF 512
#define MAX_TOKENS    16
#define MAX_ARGV      32

static int is_space(char c)
{
    return (c == ' '  || c == '\t' || c == '\n' ||
            c == '\r' || c == '\f' || c == '\v');
}

void main(int argc, char *argv[])
{
    char buf[MAX_STDIN_BUF];
    char *tokens[MAX_TOKENS];
    int token_count = 0;
    int i, len;

    if (argc < 2) {
        printf("usage: xargs command [args...]\n");
        return;
    }

    if (!getsn(buf, sizeof(buf))) {
        // empty stdin
        return;
    }

    len = strlen(buf);

    i = 0;
    while (i < len && token_count < MAX_TOKENS) {
        while (i < len && is_space(buf[i]))
            i++;
        if (i >= len)
            break;
        tokens[token_count++] = &buf[i];
        while (i < len && !is_space(buf[i]))
            i++;
        if (i < len)
            buf[i++] = '\0';
    }

    char *newargv[MAX_ARGV];
    int idx = 0;

    for (i = 1; i < argc && idx < MAX_ARGV - 1; i++) {
        newargv[idx++] = argv[i];
    }
    for (i = 0; i < token_count && idx < MAX_ARGV - 1; i++) {
        newargv[idx++] = tokens[i];
    }
    newargv[idx] = 0;

    {
        int fd = _open(-1, newargv[0]);  // program name/path
        if (fd < 0) {
            printf("xargs: cannot open %s\n", newargv[0]);
            return;
        }

        int newargc = 0;
        while (newargv[newargc] != 0)
            newargc++;

        _exec(fd, newargc, newargv);
        printf("xargs: exec failed on %s\n", newargv[0]);
        _close(fd);
        return;
    }
}
