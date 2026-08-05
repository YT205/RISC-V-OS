// viorng.c - VirtIO rng device
// 
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

#include "virtio.h"
#include "intr.h"
#include "heap.h"
#include "error.h"
#include "string.h"
#include "thread.h"
#include "devimpl.h"
// #include "assert.h"
#include "misc.h"
#include "conf.h"
#include "intr.h"
#include "console.h"

// INTERNAL CONSTANT DEFINITIONS
//

#ifndef VIORNG_BUFSZ
#define VIORNG_BUFSZ 256
#endif

#ifndef VIORNG_NAME
#define VIORNG_NAME "viorng"
#endif

#ifndef VIORNG_IRQ_PRIO
#define VIORNG_IRQ_PRIO 1
#endif

// INTERNAL TYPE DEFINITIONS
//

struct viorng_serial {
    // FIXME your code goes here
    struct serial base;
    volatile struct virtio_mmio_regs * regs;
    int irqno;
    char opened;
    // int last_idx;

    struct virtq_desc descs;
    union{
        struct virtq_avail avail;
        char reserved_avail[VIRTQ_AVAIL_SIZE(1)];
    };
    union{
        struct virtq_used used;
        char reserved_used[VIRTQ_USED_SIZE(1)];
    };

    int8_t buf[VIORNG_BUFSZ];

    struct condition viorng_cond;
};

// INTERNAL FUNCTION DECLARATIONS
//

static int viorng_serial_open(struct serial * ser);

static void viorng_serial_close(struct serial * ser);
static int viorng_serial_recv(struct serial * ser, void * buf, unsigned int bufsz);

static void viorng_isr(int irqno, void * aux);

// INTERNAL GLOBAL VARIABLES
//

static const struct serial_intf viorng_serial_intf = {
    .blksz = 1,
    .open = &viorng_serial_open,
    .close = &viorng_serial_close,
    .recv = &viorng_serial_recv
};

// EXPORTED FUNCTION DEFINITIONS
//

// Attaches a VirtIO rng device. Declared and called directly from virtio.c.

//void viorng_attach(volatile struct virtio_mmio_regs* regs, int irqno)
//Inputs: volatile struct virtio_mmio_regs* regs - VirtIO register base
//        int irqno - Interrupt number
//Outputs: None
//Description: Initializes the VirtIO RNG device and registers its interface.
void viorng_attach(volatile struct virtio_mmio_regs * regs, int irqno) {
    virtio_featset_t enabled_features, wanted_features, needed_features;
    struct viorng_serial * vrng;
    int result;
    
    assert (regs->device_id == VIRTIO_ID_RNG);

    // Signal device that we found a driver

    regs->status |= VIRTIO_STAT_DRIVER;
    // fence o,io
    __sync_synchronize();

    virtio_featset_init(needed_features);
    virtio_featset_init(wanted_features);
    result = virtio_negotiate_features(regs,
        enabled_features, wanted_features, needed_features);

    if (result != 0) {
        kprintf("%p: virtio feature negotiation failed\n", regs);
        return;
    }

    // Allocate and initialize device struct

    // FIXME your code goes here 
    vrng = kcalloc(1, sizeof(struct viorng_serial));
    vrng->regs = regs;
    vrng->irqno = irqno;
    vrng->opened = 0;
    // vrng->last_idx = 0;

    vrng->descs.addr = (uint64_t)vrng->buf;
    vrng->descs.len = VIORNG_BUFSZ;
    vrng->descs.flags = VIRTQ_DESC_F_WRITE;
    vrng->descs.next = 0;

    regs->status |= VIRTIO_STAT_DRIVER_OK; //set the driver to OK
    // fence o,oi
    __sync_synchronize();

    // FIXME your code goes here

    condition_init(&vrng->viorng_cond, "viorng_cond"); // initialize condition variable

    virtio_attach_virtq(vrng->regs, 0, 1, (uint64_t)&vrng->descs,  //desc table
        (uint64_t)&vrng->used, (uint64_t)&vrng->avail);
    serial_init(&vrng->base, &viorng_serial_intf); // initialize serial base

    register_device(VIORNG_NAME, DEV_SERIAL, vrng);  // register device
}

// int viorng_serial_open(struct serial* ser)
// Inputs: struct serial* ser - VirtIO RNG serial interface
// Outputs: int - 0 on success, -EBUSY if already open
// Description: Prepares virtqueues and enables interrupts for RNG operation.
int viorng_serial_open(struct serial * ser) {
    // FIXME your code goes here
    struct viorng_serial * const vrng =
        (void*)ser - offsetof(struct viorng_serial, base);

    if (vrng->opened){
        return -EBUSY;
    }
    trace("%s()", __func__);

    vrng->opened = 1;  // mark as opened
    vrng->avail.idx = 0;
    vrng->used.idx = 0;
    virtio_enable_virtq(vrng->regs, 0); // enable virtqueue 0
    enable_intr_source(vrng->irqno, VIORNG_IRQ_PRIO, &viorng_isr, vrng); // enable interrupt

    return 0;
}

// void viorng_serial_close(struct serial* ser)
// Inputs: struct serial* ser - VirtIO RNG serial interface
// Outputs: None
// Description: Resets virtqueues and disables RNG interrupts.
void viorng_serial_close(struct serial * ser) {
    // FIXME your code goes here
    struct viorng_serial * const vrng =
        (void*)ser - offsetof(struct viorng_serial, base); // get viorng_serial pointer

    if (!vrng->opened){ // if not opened, do nothing
        return;
    }

    vrng->opened = 0;
    virtio_reset_virtq(vrng->regs, 0); // reset virtqueue 0
    disable_intr_source(vrng->irqno); // disable interrupt
}

// int viorng_serial_recv(struct serial* ser, void* buf, unsigned int bufsz)
// Inputs: struct serial* ser - VirtIO RNG serial interface
//         void* buf - Buffer for random data
//         unsigned int bufsz - Number of bytes to read
// Outputs: int - Bytes of randomness obtained, or -EINVAL if not open
// Description: Requests entropy and writes random bytes to buf, waiting on condition variable if needed.
int viorng_serial_recv(struct serial * ser, void * buf, unsigned int bufsz) {
    // FIXME your code goes here
    struct viorng_serial * const vrng =
        (void*)ser - offsetof(struct viorng_serial, base);

    if (!vrng->opened){ // if not opened, return error
        return -EINVAL;
    }
    if(bufsz == 0){
        return 0;
    }

    int loop = (bufsz+256)/256; // number of full 256-byte reads
    int extra = bufsz % 256; // remaining bytes for last read

    int8_t * buf_ptr = ((int8_t*)buf); // pointer to current position in buf
    int pie;

    for(int i = 0; i < loop; i++){
        vrng->avail.idx = vrng->avail.idx + 1; // increment avail index
        virtio_notify_avail(vrng->regs, 0); // notify device of new avail descriptor
        pie = disable_interrupts();
        while(vrng->avail.idx != vrng->used.idx){ // wait until used index catches up
            condition_wait(&vrng->viorng_cond); // wait on condition variable
            // continue;
        }
        restore_interrupts(pie);
        if(i == loop - 1 && extra > 0){ // last iteration with extra bytes
            memcpy(buf_ptr, vrng->buf, extra);
        } else { // full 256-byte read
            memcpy(buf_ptr, vrng->buf, VIORNG_BUFSZ);
            buf_ptr = buf_ptr + VIORNG_BUFSZ;
        }
    }

    return bufsz;
}

// void viorng_isr(int irqno, void* aux)
// Inputs: int irqno - Interrupt number
//         void* aux - Auxiliary data pointer
// Outputs: None
// Description: Handles RNG device interrupts and wakes waiting threads.
void viorng_isr(int irqno, void * aux) {
    // FIXME your code goes here
    struct viorng_serial * const vrng =
        (void*)aux - offsetof(struct viorng_serial, base); // get viorng_serial pointer
    vrng->regs->interrupt_ack = vrng->regs->interrupt_status; // acknowledge interrupt
    condition_broadcast(&vrng->viorng_cond); // wake up all waiting threads
}