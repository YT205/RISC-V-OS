#include "testsuite_1.h"
#include "error.h"
#include "console.h"

#include "conf.h"
#include "console.h"
#include "intr.h"
#include "device.h"
#include "thread.h"
#include "heap.h"
#include "dev/rtc.h"
#include "dev/uart.h"
#include "dev/virtio.h"
#include "timer.h"
#include "string.h"
#include "filesys.h"
#include "error.h"
#include "cache.h"
#include "dev/ramdisk.h"
// Add args, structs, includes, defines
void run_testsuite_1() {
    
}

//mount
//create uio
//open file
//fetch
//test control fetch out of bounds, negative positions, edgae case
//test close(uio should not be valid)
//two thread to same file(invalid)



// Make whatever tests you want.
int test_1() {
    return 0;
}