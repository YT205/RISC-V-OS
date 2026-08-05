// rtc.c - Goldfish RTC driver
// 
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

#ifdef RTC_TRACE
#define TRACE
#endif

#ifdef RTC_DEBUG
#define DEBUG
#endif

#include "rtc.h"
#include "conf.h"
// #include "assert.h"
#include "misc.h"
#include "devimpl.h"
#include "console.h"
#include "string.h"
#include "heap.h"

#include "error.h"

#include <stdint.h>

// INTERNAL TYPE DEFINITIONS
// 

struct rtc_regs {
    uint32_t time_low;  // read first, latches time_high
    uint32_t time_high; //
};

struct rtc_device {
    struct serial base; // must be first
    volatile struct rtc_regs * regs;
};

// INTERNAL FUNCTION DEFINITIONS
//

static int rtc_open(struct serial * ser);
static void rtc_close(struct serial * ser);
static int rtc_recv(struct serial * ser, void * buf, unsigned int bufsz);

static uint64_t read_real_time(volatile struct rtc_regs * regs);

// INTERNAL GLOBAL VARIABLES AND CONSTANTS
//

static const struct serial_intf rtc_serial_intf = {
    .blksz = 8,
    .open = &rtc_open,
    .close = &rtc_close,
    .recv = &rtc_recv
};

// EXPORTED FUNCTION DEFINITIONS
// 

// void rtc_attach(void* mmio_base)
// Inputs: void* mmio_base - Base address of the memory-mapped RTC registers
// Outputs: None
// Description: Registers the RTC device, initializes its serial interface, and sets up memory-mapped registers.
// Side Effects: Registers the device with the system.
void rtc_attach(void * mmio_base) {
    // FIXME your code goes here
    struct rtc_device * rtc = kcalloc(1, sizeof(struct rtc_device)); // create and allocate memory

    serial_init(&rtc->base, &rtc_serial_intf); // init the device with the rtc functions

    rtc->regs = mmio_base; // set mmio base address

    register_device("rtc", DEV_SERIAL, rtc); // add to device linked list
}

int rtc_open(struct serial * ser) {
    trace("%s()", __func__);
    return 0;
}

void rtc_close(struct serial * ser) {
    trace("%s()", __func__);
}

// int rtc_recv(struct serial* ser, void* buf, unsigned int bufsz)
// Inputs: struct serial* ser - RTC serial interface
//         void* buf - Buffer to store timestamp
//         unsigned int bufsz - Size of buffer in bytes
// Outputs: int - Number of bytes written to buf
// Description: Reads the current real-time clock value and writes it to buf.
int rtc_recv(struct serial * ser, void * buf, unsigned int bufsz) {
    // FIXME your code goes here
    struct rtc_device * const rtc = (void*)ser - offsetof(struct rtc_device, base); // finds rtc_device ptr

    if (bufsz == 0){
        return 0; // nothing to copy
    }
    
    uint64_t time = read_real_time(rtc->regs); // read the time from regs

    memcpy(buf, &time, sizeof(uint64_t)); // copy time to buffer

    return sizeof(uint64_t); // return buffer copy size
}

// uint64_t read_real_time(volatile struct rtc_regs* regs)
// Inputs: volatile struct rtc_regs* regs - Pointer to RTC register base
// Outputs: uint64_t - 64-bit timestamp
// Description: Reads and returns the full 64-bit timestamp from RTC registers.
uint64_t read_real_time(volatile struct rtc_regs * regs) {
    // FIXME your code goes here
    uint32_t hi, lo;

    lo = regs->time_low; // read low first
    hi = regs->time_high; // then high

    return lo | ((uint64_t)hi << 32);// combine to form 64-bit timestamp
}