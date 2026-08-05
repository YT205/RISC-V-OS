/*! @file vioblk.c‌‌‍‍‌‍⁠‌‌​‌‌‌⁠‍‌‌​⁠‍‌‌‌‍​⁠‍‌‌‍⁠​‌‌‍‌​⁠​‍‌‌‌‌‌⁠‍‍‌​⁠⁠‌‌‌​‌​‌‍‌‍‌‍‌‌‍‍​⁠​⁠‌​‍‍‌⁠‌‍‌‍‌​‌‌‍​‌​​‍‌‍‌‍‌​⁠‍‌‍‍‍‌​​‌​⁠⁠‌
    @brief VirtIO block device
    @copyright Copyright (c) 2024-2025 University of Illinois

*/

#include "devimpl.h"
#ifdef VIOBLK_TRACE
#define TRACE
#endif

#ifdef VIOBLK_DEBUG
#define DEBUG
#endif

#include <limits.h>

#include "conf.h"
#include "console.h"
#include "device.h"
#include "heap.h"
#include "intr.h"
#include "misc.h"
#include "string.h"
#include "thread.h"
#include "uio.h"  // FCNTL
#include "virtio.h"
#include "error.h"

// COMPILE-TIME PARAMETERS
//

#ifndef VIOBLK_INTR_PRIO
#define VIOBLK_INTR_PRIO 1
#endif

#ifndef VIOBLK_NAME
#define VIOBLK_NAME "vioblk"
#endif

// INTERNAL CONSTANT DEFINITIONS
//
#define VIOBLK_BUFSZ 512

// VirtIO block device feature bits (number, *not* mask)

#define VIRTIO_BLK_F_SIZE_MAX 1
#define VIRTIO_BLK_F_SEG_MAX 2
#define VIRTIO_BLK_F_GEOMETRY 4
#define VIRTIO_BLK_F_RO 5
#define VIRTIO_BLK_F_BLK_SIZE 6
#define VIRTIO_BLK_F_FLUSH 9
#define VIRTIO_BLK_F_TOPOLOGY 10
#define VIRTIO_BLK_F_CONFIG_WCE 11
#define VIRTIO_BLK_F_MQ 12
#define VIRTIO_BLK_F_DISCARD 13
#define VIRTIO_BLK_F_WRITE_ZEROES 14
#define VIRTIO_BLK_T_IN           0 
#define VIRTIO_BLK_T_OUT          1 
// INTERNAL FUNCTION DECLARATIONS
//

/**
 * @brief Sets the virtq avail and virtq used queues such that they are available for use. (Hint,
 * read virtio.h) Enables the interupt line for the virtio device and sets necessary flags in vioblk
 * device.
 * @param sto Storage IO struct for the storage device
 * @return Return 0 on success or negative error code if error. If the given sto is already opened,
 * then return -EBUSY.
 */
static int vioblk_storage_open(struct storage* sto);

/**
 * @brief Resets the virtq avail and virtq used queues and sets necessary flags in vioblk device. If
 * the given sto is not opened, this function does nothing.
 * @param sto Storage IO struct for the storage device
 * @return None
 */
static void vioblk_storage_close(struct storage* sto);

/**
 * @brief Reads bytecnt number of bytes from the disk and writes them to buf. Achieves this by
 * repeatedly setting the appropriate registers to request a block from the disk, waiting until the
 * data has been populated in block buffer cache, and then writes that data out to buf. Thread
 * sleeps while waiting for the disk to service the request.
 * @param sto Storage IO struct for the storage device
 * @param pos The starting position for the read within the VirtIO device
 * @param buf A pointer to the buffer to fill with the read data
 * @param bytecnt The number of bytes to read from the VirtIO device into the buffer
 * @return The number of bytes read from the device, or negative error code if error
 */
static long vioblk_storage_fetch(struct storage* sto, unsigned long long pos, void* buf,
                                 unsigned long bytecnt);

/**
 * @brief Writes bytecnt number of bytes from the parameter buf to the disk. The size of the virtio
 * device should not change. You should only overwrite existing data. Write should also not create
 * any new files. Achieves this by filling up the block buffer cache and then setting the
 * appropriate registers to request the disk write the contents of the cache to the specified block
 * location. Thread sleeps while waiting for the disk to service the request.
 * @param sto Storage IO struct for the storage device
 * @param pos The starting position for the write within the VirtIO device
 * @param buf A pointer to the buffer with the data to write
 * @param bytecnt The number of bytes to write to the VirtIO device from the buffer
 * @return The number of bytes written to the device, or negative error code if error
 */
static long vioblk_storage_store(struct storage* sto, unsigned long long pos, const void* buf,
                                 unsigned long bytecnt);

/**
 * @brief Given a file io object, a specific command, and possibly some arguments, execute the
 * corresponding functions on the VirtIO block device.
 * @details Any commands such as FCNTL_GETEND should pass back through the arg variable. Do not
 * directly return the value.
 * @details FCNTL_GETEND should return the capacity of the VirtIO block device in bytes.
 * @param sto Storage IO struct for the storage device
 * @param op Operation to execute. vioblk should support FCNTL_GETEND.
 * @param arg Argument specific to the operation being performed
 * @return Status code on the operation performed
 */
static int vioblk_storage_cntl(struct storage* sto, int op, void* arg);

/**
 * @brief The interrupt handler for the VirtIO device. When an interrupt occurs, the system will
 * call this function.
 * @param irqno The interrupt request number for the VirtIO device
 * @param aux A generic pointer for auxiliary data.
 * @return None
 */
static void vioblk_isr(int irqno, void* aux);

// EXPORTED FUNCTION DEFINITIONS
//

struct vioblk_storage{
    struct storage base;
    unsigned long long capacity;
    volatile struct virtio_mmio_regs * regs;
    int irqno;
    char opened;
    // int last_idx;

    struct virtq_desc descs[3];
    union{
        struct virtq_avail avail;
        char reserved_avail[VIRTQ_AVAIL_SIZE(3)];
    };
    union{
        struct virtq_used used;
        char reserved_used[VIRTQ_USED_SIZE(3)];
    };

    int8_t buf[VIOBLK_BUFSZ];
    struct virtio_blk_req{
        uint32_t type;
        uint32_t reserved;
        uint64_t sector;
    } req;
    uint8_t status;

    struct condition vioblk_cond;
    struct lock vioblk_lock;
};



static const struct storage_intf vioblk_serial_intf = {
    .blksz = 1,
    .open = &vioblk_storage_open,
    .close = &vioblk_storage_close,
    .fetch = &vioblk_storage_fetch,
    .store = &vioblk_storage_store,
    .cntl = &vioblk_storage_cntl
};

// Attaches a VirtIO block device. Declared and called directly from virtio.c.
/**
 * @brief Initializes virtio block device with the necessary IO operation functions and sets the
 * required feature bits.
 * @param regs Memory mapped register of Virtio
 * @param irqno Interrupt request number of the device
 * @return None
 */
void vioblk_attach(volatile struct virtio_mmio_regs* regs, int irqno) {
    virtio_featset_t enabled_features, wanted_features, needed_features;
    struct vioblk_storage* vbd = kcalloc(1, sizeof(struct vioblk_storage));
    unsigned int blksz;
    int result;

    trace("%s(regs=%p,irqno=%d)", __func__, regs, irqno);

    assert(regs->device_id == VIRTIO_ID_BLOCK);

    // Signal device that we found a driver

    regs->status |= VIRTIO_STAT_DRIVER;
    __sync_synchronize();  // fence o,io

    // Negotiate features. We need:
    //  - VIRTIO_F_RING_RESET and
    //  - VIRTIO_F_INDIRECT_DESC
    // We want:
    //  - VIRTIO_BLK_F_BLK_SIZE and
    //  - VIRTIO_BLK_F_TOPOLOGY.

    virtio_featset_init(needed_features);
    virtio_featset_add(needed_features, VIRTIO_F_RING_RESET);
    virtio_featset_add(needed_features, VIRTIO_F_INDIRECT_DESC);
    virtio_featset_init(wanted_features);
    virtio_featset_add(wanted_features, VIRTIO_BLK_F_BLK_SIZE);
    virtio_featset_add(wanted_features, VIRTIO_BLK_F_TOPOLOGY);
    result = virtio_negotiate_features(regs, enabled_features, wanted_features, needed_features);

    if (result != 0) {
        kprintf("%p: virtio feature negotiation failed\n", regs);
        return;
    }

    // If the device provides a block size, use it. Otherwise, use 512.

    if (virtio_featset_test(enabled_features, VIRTIO_BLK_F_BLK_SIZE))
        blksz = regs->config.blk.blk_size;
    else
        blksz = 512;

    // blksz must be a power of two
    assert(((blksz - 1) & blksz) == 0);

    // FIXME

    vbd->regs = regs;
    vbd->irqno = irqno;
    vbd->opened = 0;
    vbd->capacity = regs->config.blk.capacity * VIOBLK_BUFSZ;

    vbd->descs[0].addr = (uint64_t)&vbd->req;
    vbd->descs[0].len = sizeof(struct virtio_blk_req);// - sizeof(vbd->req.data);
    vbd->descs[0].flags = VIRTQ_DESC_F_NEXT;
    vbd->descs[0].next = 1;

    vbd->descs[1].addr = (uint64_t)&vbd->buf;
    vbd->descs[1].len = VIOBLK_BUFSZ;
    vbd->descs[1].flags = VIRTQ_DESC_F_NEXT;
    vbd->descs[1].next = 2;

    vbd->descs[2].addr = (uint64_t)&vbd->status;
    vbd->descs[2].len = sizeof(vbd->status);
    vbd->descs[2].flags = VIRTQ_DESC_F_WRITE;
    vbd->descs[2].next = 0;

    regs->status |= VIRTIO_STAT_DRIVER_OK; //set the driver to OK

    __sync_synchronize();  // fence o,oi

    condition_init(&vbd->vioblk_cond, "vioblk_cond"); // initialize condition variable
    lock_init(&vbd->vioblk_lock);

    virtio_attach_virtq(vbd->regs, 0, 3, (uint64_t)&vbd->descs, (uint64_t)&vbd->used, (uint64_t)&vbd->avail);
    storage_init(&vbd->base, &vioblk_serial_intf, vbd->capacity); // initialize serial base

    register_device(VIOBLK_NAME, DEV_STORAGE, vbd);  // register device
}

static int vioblk_storage_open(struct storage* sto) {
    // FIXME
    struct vioblk_storage * const vbd =
        (void*)sto - offsetof(struct vioblk_storage, base);

    if (vbd->opened){
        return -EBUSY;
    }
    trace("%s()", __func__);

    vbd->opened = 1;  // mark as opened
    vbd->avail.idx = 0;
    vbd->used.idx = 0;
    virtio_enable_virtq(vbd->regs, 0); // enable virtqueue 0
    enable_intr_source(vbd->irqno, VIOBLK_INTR_PRIO, &vioblk_isr, vbd); // enable interrupt

    return 0;
    // return -ENOTSUP;
}

static void vioblk_storage_close(struct storage* sto) {
    // FIXME
    struct vioblk_storage * const vbd =
        (void*)sto - offsetof(struct vioblk_storage, base); // get viorng_serial pointer

    if (!vbd->opened){ // if not opened, do nothing
        return;
    }

    vbd->opened = 0;
    virtio_reset_virtq(vbd->regs, 0); // reset virtqueue 0
    disable_intr_source(vbd->irqno); // disable interrupt
    return;
}

static long vioblk_storage_fetch(struct storage* sto, unsigned long long pos, void* buf,
                                 unsigned long bytecnt) {
    // FIXME
    int pie;
    
    // kprintf("Here in vioblk\n");
    struct vioblk_storage * const vbd =
        (void*)sto - offsetof(struct vioblk_storage, base);

    if (!vbd->opened){ // if not opened, return error
        return -ENOTSUP;
    }
    if(bytecnt == 0 || pos < 0 || pos > vbd->capacity){
        return 0;
    }
    if(pos + bytecnt > vbd->capacity){
        bytecnt = vbd->capacity - pos;
    }

    lock_acquire(&vbd->vioblk_lock); //lock

    vbd->descs[1].flags = VIRTQ_DESC_F_NEXT | VIRTQ_DESC_F_WRITE;
    
    int loop = bytecnt / VIOBLK_BUFSZ; // number of full 512-byte reads
    int8_t * buf_ptr = ((int8_t*)buf); // pointer to current position in buf
    int bytes_read = loop * VIOBLK_BUFSZ;

    // kprintf("Num loops: %d\n", loop);
    
    for(int i = 0; i < loop; i++){
        vbd->req.type = VIRTIO_BLK_T_IN;
        vbd->req.reserved = 0;
        vbd->req.sector = (pos / VIOBLK_BUFSZ) + i;
        
        vbd->avail.ring[vbd->avail.idx % 3] = 0; // descriptor index 0
        vbd->avail.idx = vbd->avail.idx + 1; // increment avail index
        virtio_notify_avail(vbd->regs, 0);
        
        pie = disable_interrupts();
        while(vbd->avail.idx != vbd->used.idx){ // wait until used index catches up
            condition_wait(&vbd->vioblk_cond); // wait on condition variable
            // continue;
        }
        restore_interrupts(pie);
        
        if(vbd->status != 0){ // check status
            lock_release(&vbd->vioblk_lock);
            return -EIO;
        }
        if(buf == NULL){
            // kprintf("buf is null\n");
        }
        // kprintf("Buffer Content: %d\n", buf_ptr[0]);
        memcpy(buf_ptr, vbd->buf, VIOBLK_BUFSZ);
        
        buf_ptr = buf_ptr + VIOBLK_BUFSZ;
    }
    //unlock
    lock_release(&vbd->vioblk_lock);
    return bytes_read;
}

static long vioblk_storage_store(struct storage* sto, unsigned long long pos, const void* buf,
                                 unsigned long bytecnt) {
    // FIXME
    // kprintf("WRITEEE\n");
    int pie;
    struct vioblk_storage * const vbd =
        (void*)sto - offsetof(struct vioblk_storage, base);

    if (!vbd->opened){ // if not opened, return error
        return -ENOTSUP;
    }
    if(bytecnt == 0 || pos < 0 || pos > vbd->capacity){
        return 0;
    }
    if(pos + bytecnt > vbd->capacity){
        bytecnt = vbd->capacity - pos;
    }
    
    lock_acquire(&vbd->vioblk_lock);

    vbd->descs[1].flags = VIRTQ_DESC_F_NEXT;
    
    int loop = bytecnt / VIOBLK_BUFSZ; // number of full 512-byte reads
    int8_t * buf_ptr = ((int8_t*)buf); // pointer to current position in buf
    int bytes_wrote = loop * VIOBLK_BUFSZ;

    for(int i = 0; i < loop; i++){
        vbd->req.type = VIRTIO_BLK_T_OUT;
        vbd->req.reserved = 0;
        vbd->req.sector = (pos / VIOBLK_BUFSZ) + i;

        memcpy(vbd->buf, buf_ptr, VIOBLK_BUFSZ);
        buf_ptr = buf_ptr + VIOBLK_BUFSZ;

        vbd->avail.ring[vbd->avail.idx % 3] = 0; // descriptor index 0
        vbd->avail.idx = vbd->avail.idx + 1; // increment avail index
        virtio_notify_avail(vbd->regs, 0);

        pie = disable_interrupts();
        while(vbd->avail.idx != vbd->used.idx){ // wait until used index catches up
            condition_wait(&vbd->vioblk_cond); // wait on condition variable
            // continue;
        }
        restore_interrupts(pie);

        if(vbd->status != 0){ // check status
            lock_release(&vbd->vioblk_lock);
            return -EIO;
        }
    }
    lock_release(&vbd->vioblk_lock);
    return bytes_wrote;
}

static int vioblk_storage_cntl(struct storage* sto, int op, void* arg) {
    // FIXME
    struct vioblk_storage * const vbd =
        (void*)sto - offsetof(struct vioblk_storage, base);

    if (!vbd->opened){ // if not opened, return error
        return -ENOTSUP;
    }

    switch(op){
        case FCNTL_GETEND:
            *(unsigned long long*)arg = vbd->regs->config.blk.capacity * 512; // set capacity in bytes
            return 0;
        default:
            return -ENOTSUP;
    }
    // return -ENOTSUP;
}

static void vioblk_isr(int irqno, void* aux) {
    // FIXME
    // kprintf("Vioblk isr\n");
    struct vioblk_storage * const vbd =
        (void*)aux - offsetof(struct vioblk_storage, base); // get viorng_serial pointer
    vbd->regs->interrupt_ack = vbd->regs->interrupt_status; // acknowledge interrupt
    condition_broadcast(&vbd->vioblk_cond); // wake up all waiting threads
}
