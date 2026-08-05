// uart.c -  NS8250-compatible serial port
//
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

#ifdef UART_TRACE
#define TRACE
#endif

#ifdef UART_DEBUG
#define DEBUG
#endif

#include "conf.h"
// #include "assert.h"
#include "misc.h"
#include "uart.h"
#include "devimpl.h"
#include "intr.h"
#include "heap.h"
#include "thread.h"
#include "console.h"

#include "error.h"

#include <stdint.h>

// COMPILE-TIME CONSTANT DEFINITIONS
//

#ifndef UART_RBUFSZ
#define UART_RBUFSZ 64
#endif

#ifndef UART_INTR_PRIO
#define UART_INTR_PRIO 1
#endif

#ifndef UART_DEVNAME
#define UART_DEVNAME "uart"
#endif


// INTERNAL TYPE DEFINITIONS
// 

struct uart_regs {
    union {
        char rbr; // DLAB=0 read
        char thr; // DLAB=0 write
        uint8_t dll; // DLAB=1
    };
    
    union {
        uint8_t ier; // DLAB=0
        uint8_t dlm; // DLAB=1
    };
    
    union {
        uint8_t iir; // read
        uint8_t fcr; // write
    };

    uint8_t lcr;
    uint8_t mcr;
    uint8_t lsr;
    uint8_t msr;
    uint8_t scr;
};

#define LCR_DLAB (1 << 7)
#define LSR_OE (1 << 1)
#define LSR_DR (1 << 0)
#define LSR_THRE (1 << 5)
#define IER_DRIE (1 << 0)
#define IER_THREIE (1 << 1)

// Simple fixed-size ring buffer

struct ringbuf {
    unsigned int hpos; // head of queue (from where elements are removed)
    unsigned int tpos; // tail of queue (where elements are inserted)
    char data[UART_RBUFSZ];
};

// UART device structure

struct uart_serial {
    struct serial base;
    volatile struct uart_regs * regs;
    int irqno;
    char opened;

    unsigned long rxovrcnt; ///< number of times OE was set
    
    struct condition rxbnotempty; ///< signalled when rxbuf becomes not empty
    struct condition txbnotfull;  ///< signalled when txbuf becomes not full

    struct ringbuf rxbuf;
    struct ringbuf txbuf;

    struct lock rxlock;
    struct lock txlock;
};

// INTERNAL FUNCTION DEFINITIONS
//

static int uart_serial_open(struct serial * ser);
static void uart_serial_close(struct serial * ser);
static int uart_serial_recv(struct serial * ser, void * buf, unsigned int bufsz);
static int uart_serial_send(struct serial * ser, const void * buf, unsigned int bufsz);

static void uart_isr(int srcno, void * aux);

// Ring buffer (struct rbuf) functions

static void rbuf_init(struct ringbuf * rbuf);
static int rbuf_empty(const struct ringbuf * rbuf);
static int rbuf_full(const struct ringbuf * rbuf);
static void rbuf_putc(struct ringbuf * rbuf, char c);
static char rbuf_getc(struct ringbuf * rbuf);

// INTERNAL GLOBAL VARIABLES
//

static const struct serial_intf uart_serial_intf = {
    .blksz = 1,
    .open = &uart_serial_open,
    .close = &uart_serial_close,
    .recv = &uart_serial_recv,
    .send = &uart_serial_send
};

// EXPORTED FUNCTION DEFINITIONS
// 


void attach_uart(void * mmio_base, int irqno) {
    struct uart_serial * uart;

    trace("%s(%p,%d)", __func__, mmio_base, irqno);
    
    // UART0 is used for the console and should not be attached as a normal
    // device. It should already be initialized by console_init(). We still
    // register the device (to reserve the name uart0), but pass a NULL device
    // pointer, so that find_serial("uart", 0) returns NULL.

    if (mmio_base == (void*)UART0_MMIO_BASE) {
        register_device(UART_DEVNAME, DEV_SERIAL, NULL);
        return;
    }
    
    uart = kcalloc(1, sizeof(struct uart_serial));

    uart->regs = mmio_base;
    uart->irqno = irqno;
    uart->opened = 0;

    // Initialize condition variables. The ISR is registered when our interrupt
    // source is enabled in uart_serial_open().

    condition_init(&uart->rxbnotempty, "uart.rxnotempty");
    condition_init(&uart->txbnotfull, "uart.txnotfull");

    // lock_init(&uart->rxlock);
    // lock_init(&uart->txlock);

    // Initialize hardware

    uart->regs->ier = 0;
    uart->regs->lcr = LCR_DLAB;
    // fence o,o ?
    uart->regs->dll = 0x01;
    uart->regs->dlm = 0x00;
    // fence o,o ?
    uart->regs->lcr = 0; // DLAB=0

    serial_init(&uart->base, &uart_serial_intf);
    register_device(UART_DEVNAME, DEV_SERIAL, uart);
}

//int uart_serial_open(struct serial* ser)
//Inputs: struct serial* ser - UART serial interface
//Outputs: int - 0 on success, -EBUSY if already open
//Description: Initializes UART buffers, enables interrupts, and marks UART as open.
int uart_serial_open(struct serial * ser) {
    struct uart_serial * const uart =
        (void*)ser - offsetof(struct uart_serial, base);

    trace("%s()", __func__);

    if (uart->opened)
        return -EBUSY;
    
    // Reset receive and transmit buffers
    
    rbuf_init(&uart->rxbuf);
    rbuf_init(&uart->txbuf);

    // Read receive buffer register to flush any stale data in hardware buffer

    uart->regs->rbr; // forces a read because uart->regs is volatile

    // Enable interrupts when data ready (DR) status asserted

    // FIXME your code goes here
    uart->regs->ier |= IER_DRIE; // enable DR interupt

    uart->opened = 1; // mark as open

    enable_intr_source(uart->irqno, UART_INTR_PRIO, &uart_isr, uart); // register isr

    return 0;
}

//void uart_serial_close(struct serial* ser)
//Inputs: struct serial* ser - UART serial interface
//Outputs: None
//Description: Disables interrupts and closes UART communication if open.
void uart_serial_close(struct serial * ser) {
    struct uart_serial * const uart =
        (void*)ser - offsetof(struct uart_serial, base);

    trace("%s()", __func__);

    // FIXME your code goes here

    if (!uart->opened){
        return;
    }

    uart->regs->ier &= ~IER_DRIE;

    uart->opened = 0;

    disable_intr_source(uart->irqno);
}


//int uart_serial_recv(struct serial* ser, void* buf, unsigned int bufsz)
//Inputs: struct serial* ser - UART serial interface
//        void* buf - Buffer for incoming data
//        unsigned int bufsz - Max bytes to read
//Outputs: int - Number of bytes received, or -EINVAL on error
//Description: Reads data from the UART receive buffer, waiting on a condition variable if empty.
int uart_serial_recv(struct serial * ser, void * buf, unsigned int bufsz) {
    // FIXME your code goes here
    struct uart_serial * const uart = 
        (void*)ser - offsetof(struct uart_serial, base); // finds uart ptr

    if(!uart->opened){ // if not open then error
        return -EINVAL;
    }

    if(bufsz > UART_RBUFSZ){ // if request bigger than bufsz then error
        return -EINVAL;
    }

    // lock_acquire(&uart->rxlock);

    uart->regs->ier |= IER_DRIE; //notify DR interupt
    int pie = disable_interrupts();
    while(rbuf_empty(&uart->rxbuf)){ // spin wait till buf not empty
        condition_wait(&uart->rxbnotempty);
        // continue;
    }
    restore_interrupts(pie);
    int i;
    for(i = 0; i < bufsz; i++){ // buf size times
        if(rbuf_empty(&uart->rxbuf)){ // if all read return number read
            break;
        }
        ((char*)buf)[i] = rbuf_getc(&uart->rxbuf); // get from buffer
    }
    // lock_release(&uart->rxlock);

    return i;
}


//int uart_serial_send(struct serial* ser, const void* buf, unsigned int bufsz)
//Inputs: struct serial* ser - UART serial interface
//        const void* buf - Data to send
//        unsigned int bufsz - Number of bytes to send
//Outputs: int - Number of bytes sent, or -EINVAL on error
//Description: Sends data through the UART transmit buffer, waiting on a condition variable if full.
int uart_serial_send(struct serial * ser, const void * buf, unsigned int bufsz) {
    // FIXME your code goes here
    struct uart_serial * const uart = 
        (void*)ser - offsetof(struct uart_serial, base); // finds uart ptr
    int pie;

    if(!uart->opened){ // if not open then error
        return -EINVAL;
    }

    // if(bufsz > UART_RBUFSZ){ // if request bigger than bufsz then error
    //     return -EINVAL;
    // }

    // lock_acquire(&uart->txlock);

    for(int i = 0; i < bufsz; i++){ //for buf size
        pie = disable_interrupts();
        while(rbuf_full(&uart->txbuf)){ // wait for a empty spot

            condition_wait(&uart->txbnotfull);
            // continue;
        }
        restore_interrupts(pie);
        rbuf_putc(&uart->txbuf, ((char*)buf)[i]); // put into buffer
        uart->regs->ier |= IER_THREIE; //notify THRE interupt
    }

    // lock_release(&uart->txlock);

    return bufsz;
}

//void uart_isr(int srcno, void* aux)
//Inputs: int srcno - UART interrupt source number
//        void* aux - Auxiliary data pointer
//Outputs: None
//Description: Handles UART interrupts for incoming and outgoing data.
//Side Effects: Updates UART buffers and signals waiting threads.
void uart_isr(int srcno, void * aux) {
    // FIXME your code goes here
    trace("\n\nHELLOOOOOO\n\n");
    struct uart_serial * const uart = 
        (void*)aux - offsetof(struct uart_serial, base); // finds uart ptr

    int pie = disable_interrupts();
    if((uart->regs->lsr & LSR_DR)){ // data ready
        if(!rbuf_full(&uart->rxbuf)){ // if not full
            rbuf_putc(&uart->rxbuf, uart->regs->rbr); // read from rbr
            condition_broadcast(&uart->rxbnotempty); // signal not empty
        } else { 
            uart->regs->ier &= ~IER_DRIE; // disable DR interupt
        }
    }

    if((uart->regs->lsr & LSR_THRE)){ // transmit holding register empty
        if(!rbuf_empty(&uart->txbuf)){ // if not empty
            uart->regs->thr = rbuf_getc(&uart->txbuf); // write to thr
            condition_broadcast(&uart->txbnotfull);
        } else {
            uart->regs->ier &= ~IER_THREIE; // disable THRE interupt
        } 
    }
    restore_interrupts(pie);
}

void rbuf_init(struct ringbuf * rbuf) {
    rbuf->hpos = 0;
    rbuf->tpos = 0;
}



int rbuf_empty(const struct ringbuf * rbuf) {
    return (rbuf->hpos == rbuf->tpos);
}


int rbuf_full(const struct ringbuf * rbuf) {
    return (rbuf->tpos - rbuf->hpos == UART_RBUFSZ);
}


void rbuf_putc(struct ringbuf * rbuf, char c) {
    uint_fast16_t tpos;

    tpos = rbuf->tpos;
    rbuf->data[tpos % UART_RBUFSZ] = c;
    asm volatile ("" ::: "memory");
    rbuf->tpos = tpos + 1;
}

char rbuf_getc(struct ringbuf * rbuf) {
    uint_fast16_t hpos;
    char c;

    hpos = rbuf->hpos;
    c = rbuf->data[hpos % UART_RBUFSZ];
    asm volatile ("" ::: "memory");
    rbuf->hpos = hpos + 1;
    return c;
}

// The functions below provide polled uart input and output for the console.

#define UART0 (*(volatile struct uart_regs*)UART0_MMIO_BASE)

void console_device_init(void) {
    UART0.ier = 0x00;

    // Configure UART0. We set the baud rate divisor to 1, the lowest value,
    // for the fastest baud rate. In a physical system, the actual baud rate
    // depends on the attached oscillator frequency. In a virtualized system,
    // it doesn't matter.
    
    UART0.lcr = LCR_DLAB;
    UART0.dll = 0x01;
    UART0.dlm = 0x00;

    // The com0_putc and com0_getc functions assume DLAB=0.

    UART0.lcr = 0;
}

void console_device_putc(char c) {
    // Spin until THR is empty
    while (!(UART0.lsr & LSR_THRE))
        continue;

    UART0.thr = c;
}

char console_device_getc(void) {
    // Spin until RBR contains a byte
    while (!(UART0.lsr & LSR_DR))
        continue;
    
    return UART0.rbr;
}