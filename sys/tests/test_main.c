// tests/test_main.c - KTFS tests (create + listing)
//
// This runs in place of main.c when linking with blob.o.
//

#include "conf.h"
#include "console.h"
#include "intr.h"
#include "device.h"
#include "thread.h"
#include "heap.h"
#include "timer.h"
#include "dev/rtc.h"
#include "dev/uart.h"
#include "dev/virtio.h"
#include "timer.h"
#include "string.h"
#include "filesys.h"
#include "error.h"
#include "cache.h"
#include "elf.h"
#include "process.h"

#define CMNTNAME   "c"
#define DEVMNTNAME "dev"
#define CDEVNAME   "vioblk"
#define CDEVINST   0

#ifndef NUART
#define NUART 2
#endif

#ifndef NVIODEV
#define NVIODEV 8
#endif

static void attach_devices(void);
static void mount_cdrive(void);

void main(void) {
    // extern char _kimg_end[]; // provided by kernel.ld
    console_init();
    intrmgr_init();
    devmgr_init();
    thrmgr_init();
    memory_init();
    procmgr_init();
    // timer_init();

    attach_devices();
    enable_interrupts();

    mount_cdrive();

    // Run the testsuite
    // run_testsuite_1();
}

void attach_devices(void) {
    int i;
    int result;

    rtc_attach((void*)RTC_MMIO_BASE);

    for (i = 0; i < NUART; i++)
        attach_uart((void*)UART_MMIO_BASE(i), UART0_INTR_SRCNO+i);
    
    for (i = 0; i < NVIODEV; i++)
        attach_virtio((void*)VIRTIO_MMIO_BASE(i), VIRTIO0_INTR_SRCNO+i);

    result = mount_devfs(DEVMNTNAME);

    if (result != 0) {
        kprintf("mount_devfs(%s) failed: %s\n",
            CDEVNAME, error_name(result));
        halt_failure();
    }
}

void mount_cdrive(void) {
    struct storage * hd;
    struct cache * cache;
    int result;

    hd = find_storage(CDEVNAME, CDEVINST);

    if (hd == NULL) {
        kprintf("Storage device %s%d not found\n", CDEVNAME, CDEVINST);
        halt_failure();
    }

    result = storage_open(hd);

    if (result != 0) {
        kprintf("storage_open failed on %s%d: %s\n",
            CDEVNAME, CDEVINST, error_name(result));
        halt_failure();
    }

    result = create_cache(hd, &cache);

    if (result != 0) {
        kprintf("create_cache(%s%d) failed: %s\n",
            CDEVNAME, CDEVINST, error_name(result));
        halt_failure();
    }

    result = mount_ktfs(CMNTNAME, cache);

    if (result != 0) {
        kprintf("mount_ktfs(%s, cache(%s%d)) failed: %s\n",
            CMNTNAME, CDEVNAME, CDEVINST, error_name(result));
        halt_failure();
    }

    struct uio * test_uio;
    struct uio * uart_uio;
    int res = open_file(CMNTNAME, "goldshell.elf", &test_uio);
    kprintf("open_file returned %d\n", res);
    // int res = open_file(DEVMNTNAME, "uart1", &uart_uio);
    // current_process()->uiotab[2] = uart_uio; // stdin
    process_exec(test_uio, 0, NULL);
}
