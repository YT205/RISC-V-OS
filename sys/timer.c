// timer.c - A timer system
// 
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//


#ifdef TIMER_TRACE
#define TRACE
#endif

#ifdef TIMER_DEBUG
#define DEBUG
#endif

#include "timer.h"
#include "thread.h"
#include "riscv.h"
// #include "assert.h"
#include "misc.h"
#include "intr.h"
#include "conf.h"
#include "see.h" // for set_stcmp
#include <stddef.h>

// EXPORTED GLOBAL VARIABLE DEFINITIONS
// 

#define TIMER_SLICE_TICKS (TIMER_FREQ / 100)

char timer_initialized = 0;

static uint64_t next_preempt_twake;

volatile int timer_slice_elapsed = 0;

// INTERNVAL GLOBAL VARIABLE DEFINITIONS
//

static struct alarm * sleep_list;

// INTERNAL FUNCTION DECLARATIONS
//

// EXPORTED FUNCTION DEFINITIONS
//

void timer_init(void) {
    uint64_t now = rdtime();
    sleep_list = NULL;
    next_preempt_twake = now + TIMER_SLICE_TICKS;

    set_stcmp(next_preempt_twake);
    // set_stcmp(UINT64_MAX);
    timer_initialized = 1;
}


// Inputs: al - pointer to alarm struct
//         name - name of alarm
// Outputs: None
// Side effects: Initializes cond var isnide alarm, sets alrm->next pointer to NULL, records time
void alarm_init(struct alarm * al, const char * name) {
    // FIXME your code goes here
    if (name == NULL) // if no name, use alarm
        condition_init(&al->cond, "alarm");
    else
        condition_init(&al->cond, name);

    al->next = NULL; // no connections, set next to NULL and set time
    al->twake = rdtime();
}


// Inputs: al - pointer to alarm struct
//         tcnt - time delay added to al->twake
// Outputs: None
// Side effects: Updates al->twake by adding tcnt, puts current thread to sleep
void alarm_sleep(struct alarm * al, unsigned long long tcnt) {
    unsigned long long now;
    struct alarm * prev;
    int pie;

    now = rdtime();

    // If the tcnt is so large it wraps around, set it to UINT64_MAX

    if (UINT64_MAX - al->twake < tcnt)
        al->twake = UINT64_MAX;
    else
        al->twake += tcnt;
    
    // If the wake-up time has already passed, return

    if (al->twake <= now)
        return;
    
    // FIXME your code goes here

    pie = disable_interrupts(); // temp disable int (resotred later)

    struct alarm *curr = sleep_list; // find insert in list 
    prev = NULL;

    while (curr != NULL && curr->twake <= al->twake){
        prev = curr;
        curr = curr->next;
    }

    if (prev != NULL) // link the new node between prev and curr (standard linked list insert)
        prev->next = al;
    else 
        sleep_list = al;
    al->next = curr;

    if (sleep_list == al){ // if head inset, update so next timer interrupt is at al->twake
        set_stcmp(al->twake);}

    condition_wait(&al->cond); // gts
    restore_interrupts(pie);
}

// Resets the alarm so that the next sleep increment is relative to the time
// alarm_reset is called.

void alarm_reset(struct alarm * al) {
    al->twake = rdtime();
}

void alarm_sleep_sec(struct alarm * al, unsigned int sec) {
    alarm_sleep(al, sec * TIMER_FREQ);
}

void alarm_sleep_ms(struct alarm * al, unsigned long ms) {
    alarm_sleep(al, ms * (TIMER_FREQ / 1000));
}

void alarm_sleep_us(struct alarm * al, unsigned long us) {
    alarm_sleep(al, us * (TIMER_FREQ / 1000 / 1000));
}

void sleep_sec(unsigned int sec) {
    sleep_ms(1000UL * sec);
}

void sleep_ms(unsigned long ms) {
    sleep_us(1000UL * ms);
}

void sleep_us(unsigned long us) {
    struct alarm al;

    alarm_init(&al, "sleep");
    alarm_sleep_us(&al, us);
}


// Inputs: None
// Outputs: None
// Side effects: Removes alarms were twake < now, wakes sleepers
void handle_timer_interrupt(void) {
    struct alarm * head = sleep_list;
    struct alarm * next;
    uint64_t now;

    now = rdtime();

    trace("[%lu] %s()", now, __func__);
    debug("[%lu] mtcmp = %lu", now, rdtime());

    // FIXME your code goes here

    while (head != NULL && head->twake <= now){ // wake up all alarms that need to wake up (twake <= now)
        next = head->next;
        head->next = NULL;
        condition_broadcast(&head->cond);
        head = next;
    }
    sleep_list = head; // set new head

    // if (sleep_list != NULL) // if we still have a head (sleep_lst poitns to next alarm that hasnt fired)
    //     set_stcmp(sleep_list->twake); // schedule next timer interrupt
    // else
    //     set_stcmp(UINT64_MAX); // no more wake ups

    if (now >= next_preempt_twake) {
        timer_slice_elapsed = 1;
        while (next_preempt_twake <= now){
            next_preempt_twake += TIMER_SLICE_TICKS;
        }
    }

    uint64_t next_tcmp = next_preempt_twake;

    if (sleep_list != NULL && sleep_list->twake < next_tcmp) {
        next_tcmp = sleep_list->twake;
    }

    set_stcmp(next_tcmp);
}
