/*! @file uio.c‌‌‍‍‌‍⁠‌‌​‌‌‌⁠‍‌‌​⁠‍‌‌‌‍​⁠‍‌‌‍⁠​‌‌‍‌​⁠​‍‌‌‌‌‌⁠‍‍‌​⁠⁠‌‌‌​‌​‌‍‌‍‌‍‌‌‍‍​⁠​⁠‌​‍‍‌⁠‌‍‌‍‌​‌‌‍​‌​​‍‌‍‌‍‌​⁠‍‌‍‍‍‌​​‌​⁠⁠‌
    @brief Uniform I/O interface
    @copyright Copyright (c) 2024-2025 University of Illinois

*/

#ifdef UIO_DEBUG
#define DEBUG
#endif

#ifdef UIO_TRACE
#define TRACE
#endif

#include "uio.h"

#include <stddef.h>  // for NULL and offsetof

#include "error.h"
#include "heap.h"
#include "memory.h"
#include "misc.h"
#include "string.h"
#include "thread.h"
#include "uioimpl.h"
#include "intr.h"

static void nulluio_close(struct uio* uio);

static long nulluio_read(struct uio* uio, void* buf, unsigned long bufsz);

static long nulluio_write(struct uio* uio, const void* buf, unsigned long buflen);

// INTERNAL GLOBAL VARIABLES AND CONSTANTS
//

#define PIPE_BUF_SIZE 512  // you can change this if spec says something else

struct pipe_state {
    char *buf;
    unsigned long cap;
    unsigned long size;
    unsigned long rd;
    unsigned long wr;

    struct condition can_read;
    struct condition can_write;

    int read_open;
    int write_open;

    int reader_dead;
    int writer_dead;
};

struct pipe_uio {
    struct uio uio;
    struct pipe_state *ps;
};

// forward declarations
static void pipe_close(struct uio *uio);
static long pipe_read(struct uio *uio, void *buf, unsigned long bufsz);
static long pipe_write(struct uio *uio, const void *buf, unsigned long buflen);

static const struct uio_intf pipe_reader_intf = {
    .close = &pipe_close,
    .read  = &pipe_read,
    .write = NULL,
    .cntl  = NULL,
};

static const struct uio_intf pipe_writer_intf = {
    .close = &pipe_close,
    .read  = NULL,
    .write = &pipe_write,
    .cntl  = NULL,
};

void uio_close(struct uio* uio) {
    debug("uio_close: refcnt=%d, has_close=%d", uio->refcnt, (uio->intf->close != NULL));

    if (uio->refcnt > 0) {
        uio->refcnt--;
        // debug("uio_close: decremented refcnt to %d", uio->refcnt);
    }

    if (uio->refcnt == 0 && uio->intf->close != NULL) {
        // debug("uio_close: calling close method");
        uio->intf->close(uio);
    } else if (uio->refcnt > 0) {
        // debug("uio_close: NOT calling close (refcnt=%d still has references)", uio->refcnt);
    }
}

long uio_read(struct uio* uio, void* buf, unsigned long bufsz) {
    if (uio->intf->read != NULL) {
        if (0 <= (long)bufsz)
            return uio->intf->read(uio, buf, bufsz);
        else
            return -EINVAL;
    } else
        return -ENOTSUP;
}

long uio_write(struct uio* uio, const void* buf, unsigned long buflen) {
    if (uio->intf->write != NULL) {
        if (0 <= (long)buflen)
            return uio->intf->write(uio, buf, buflen);
        else
            return -EINVAL;
    } else
        return -ENOTSUP;
}

int uio_cntl(struct uio* uio, int op, void* arg) {
    if (uio->intf->cntl != NULL)
        return uio->intf->cntl(uio, op, arg);
    else
        return -ENOTSUP;
}

unsigned long uio_refcnt(const struct uio* uio) {
    assert(uio != NULL);
    return uio->refcnt;
}

int uio_addref(struct uio* uio) { return ++uio->refcnt; }

struct uio* create_null_uio(void) {
    static const struct uio_intf nulluio_intf = {
        .close = &nulluio_close, .read = &nulluio_read, .write = &nulluio_write};

    static struct uio nulluio = {.intf = &nulluio_intf, .refcnt = 0};

    return &nulluio;
}

static void nulluio_close(struct uio* uio) {
    // ...
}

static long nulluio_read(struct uio* uio, void* buf, unsigned long bufsz) {
    // ...
    return -ENOTSUP;
}

static long nulluio_write(struct uio* uio, const void* buf, unsigned long buflen) {
    // ...
    return -ENOTSUP;
}

void create_pipe(struct uio **wptr, struct uio **rptr) {
    struct pipe_state *ps;
    struct pipe_uio *wu;
    struct pipe_uio *ru;

    assert(wptr != NULL && rptr != NULL);

    ps = kmalloc(sizeof(*ps));

    ps->buf = kmalloc(PIPE_BUF_SIZE);

    ps->cap = PIPE_BUF_SIZE;
    ps->size = 0;
    ps->rd = 0;
    ps->wr = 0;

    condition_init(&ps->can_read,  "pipe_can_read");
    condition_init(&ps->can_write, "pipe_can_write");

    ps->read_open = 1;
    ps->write_open = 1;
    ps->reader_dead = 0;
    ps->writer_dead = 0;

    wu = kmalloc(sizeof(*wu));
    wu->uio.intf = &pipe_writer_intf;
    wu->uio.refcnt = 1;
    wu->ps = ps;

    ru = kmalloc(sizeof(*ru));
    ru->uio.intf = &pipe_reader_intf;
    ru->uio.refcnt = 1;
    ru->ps = ps;

    *wptr = &wu->uio;
    *rptr = &ru->uio;
}

static struct pipe_uio *pipe_from_uio(struct uio *uio) {
    return (struct pipe_uio *)((char *)uio - offsetof(struct pipe_uio, uio));
}

static long pipe_read(struct uio *uio, void *buf, unsigned long bufsz) {
    struct pipe_uio *pu = pipe_from_uio(uio);
    struct pipe_state *ps = pu->ps;
    char *dst = (char *)buf;
    unsigned long nread = 0;
    int pie;

    if (bufsz == 0)
        return 0;

    pie = disable_interrupts();

    while (ps->size == 0 && ps->write_open) {
        condition_wait(&ps->can_read);
    }

    if (ps->size == 0 && !ps->write_open) {
        restore_interrupts(pie);
        return 0;   // EOF
    }

    while (nread < bufsz && ps->size > 0) {
        dst[nread] = ps->buf[ps->rd];
        ps->rd = (ps->rd + 1) % ps->cap;
        ps->size--;
        nread++;
    }

    if (nread > 0)
        condition_broadcast(&ps->can_write);

    restore_interrupts(pie);
    return (long)nread;
}

static long pipe_write(struct uio *uio, const void *buf, unsigned long buflen) {
    struct pipe_uio *pu = pipe_from_uio(uio);
    struct pipe_state *ps = pu->ps;
    const char *src = (const char *)buf;
    unsigned long nwritten = 0;
    int pie;

    if (buflen == 0)
        return 0;

    pie = disable_interrupts();

    if (!ps->read_open) {
        restore_interrupts(pie);
        return -EPIPE;
    }

    while (nwritten < buflen) {
        while (ps->size == ps->cap && ps->read_open) {
            condition_wait(&ps->can_write);
        }

        if (!ps->read_open) {
            restore_interrupts(pie);
            return (nwritten > 0) ? (long)nwritten : -EPIPE;
        }

        while (nwritten < buflen && ps->size < ps->cap) {
            ps->buf[ps->wr] = src[nwritten];
            ps->wr = (ps->wr + 1) % ps->cap;
            ps->size++;
            nwritten++;
        }

        condition_broadcast(&ps->can_read);
    }

    restore_interrupts(pie);
    return (long)nwritten;
}

static void pipe_close(struct uio *uio) {
    struct pipe_uio *pu = pipe_from_uio(uio);
    struct pipe_state *ps = pu->ps;
    int pie;

    pie = disable_interrupts();

    if (uio->intf == &pipe_writer_intf) {
        if (ps->write_open) {
            ps->write_open = 0;
            condition_broadcast(&ps->can_read);
        }
        ps->writer_dead = 1;
    } else if (uio->intf == &pipe_reader_intf) {
        if (ps->read_open) {
            ps->read_open = 0;
            condition_broadcast(&ps->can_write);
        }
        ps->reader_dead = 1;
    }

    if (ps->reader_dead && ps->writer_dead) {
        kfree(ps->buf);
        kfree(ps);
    }

    restore_interrupts(pie);

    kfree(pu);
}
