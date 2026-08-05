/*! @file process.c
    @brief user process
    @copyright Copyright (c) 2024-2025 University of Illinois
    @license SPDX-License-identifier: NCSA

*/

/*!
 * @brief Enables trace messages for process.c
 */
#ifdef PROCESS_TRACE
#define TRACE
#endif

/*!
 * @brief Enables debug messages for process.c
 */
#ifdef PROCESS_DEBUG
#define DEBUG
#endif

#include "process.h"

#include "conf.h"
#include "elf.h"
#include "error.h"
#include "filesys.h"
#include "heap.h"
#include "memory.h"
#include "misc.h"
#include "riscv.h"
#include "string.h"
#include "thread.h"
#include "trap.h"
#include "uio.h"
#include "console.h"
#include "timer.h"

// COMPILE-TIME PARAMETERS
//

/*!
 * @brief Maximum number of processes
 */
#ifndef NPROC
#define NPROC 16
#endif

// INTERNAL FUNCTION DECLARATIONS
//

static int build_stack(void* stack, int argc, char** argv);

void fork_func(struct condition* done, struct trap_frame* tfr);

// static void fork_func(struct condition* forked, struct trap_frame* tfr);

// INTERNAL GLOBAL VARIABLES
//

/*!
 * @brief The main user process struct
 */
static struct process main_proc;

static struct process* proctab[NPROC] = {&main_proc};

// EXPORTED GLOBAL VARIABLES
//

char procmgr_initialized = 0;

// EXPORTED FUNCTION DEFINITIONS

void procmgr_init(void) {
    assert(memory_initialized && heap_initialized);
    assert(!procmgr_initialized);

    main_proc.tid = running_thread();
    main_proc.mtag = active_mspace();
    thread_set_process(main_proc.tid, &main_proc);
    main_proc.uiotab[0] = create_null_uio();
    procmgr_initialized = 1;
    timer_init();
}

int process_exec(struct uio* exefile, int argc, char** argv) {
    // FIXME
    
    for(int i = 0; i < argc; i++){
        if(validate_vstr(argv[i], PTE_U | PTE_W | PTE_R) != 0){//check ug flags right now we have user and read
            return -EINVAL;
        }
    }
    
    char * pptr = (char*)alloc_phys_page();
    if(pptr == NULL) return -ENOMEM;

    char * entry_ptr;

    int stack_len = build_stack(pptr, argc, argv);

    reset_active_mspace();

    int elf_res = elf_load(exefile, (void (**)(void))&entry_ptr);
    if(elf_res != 0){
        kprintf("ELF LOAD FAILED WITH ERROR: %d\n", elf_res);
        free_phys_page(pptr);
        return elf_res;
    }

    uio_close(exefile);

    map_page(UMEM_END_VMA - PAGE_SIZE, pptr, PTE_R | PTE_W | PTE_U);
    // kprintf("VMA: %x\n", UMEM_END_VMA - PAGE_SIZE);
    // sfence_vma();

    struct trap_frame *tfr = kcalloc(1, sizeof(struct trap_frame));
    tfr->a0 = argc;
    tfr->a1 = (long)(UMEM_END_VMA - stack_len);
    tfr->sp = (void *)(UMEM_END_VMA - stack_len);
    tfr->sepc = (void *)entry_ptr;
    tfr->ra = (void *)process_exit;
    tfr->sstatus = csrr_sstatus();
    tfr->sstatus &= ~RISCV_SSTATUS_SPP;
    tfr->sstatus |= RISCV_SSTATUS_SPIE; 

    trap_frame_jump(tfr, running_thread_stack_base());
    return 0;
}


int process_fork(const struct trap_frame* tfr) {
    // FIXME

    int pid = -1;
    for (int i = 0; i < NPROC; i++) {
        if (proctab[i] == NULL) {
            pid = i;
            break;
        }
    }

    if (pid < 0) {
        return -EMPROC;
    }

    struct process *parent = current_process();
    mtag_t child_mspace = clone_active_mspace();

    if (!child_mspace){
        return -ENOMEM;
    }

    struct process *child = kcalloc(1, sizeof(struct process));

    if (!child) {
        return -EINVAL;
    }

    child->mtag = child_mspace;
    proctab[pid] = child;

    for (int i = 0; i < 16; i++) {
        if (parent->uiotab[i] != NULL) {
            child->uiotab[i] = parent->uiotab[i];
            uio_addref(child->uiotab[i]);
        }
    }

    struct trap_frame *child_tfr = kcalloc(1, sizeof(struct trap_frame));

    // if (!child_tfr) {
    //     for (int i = 0; i < 16; i++){
    //         if(child->uiotab[i] != NULL){
    //             uio_close(child->uiotab[i]);
    //         }
    //     }
    //     // discard_active_mspace();
    //     proctab[pid] = NULL;
    //     // kfree(child);
    //     return -EINVAL;
    // }

    memcpy(child_tfr, tfr, sizeof(struct trap_frame));
    child_tfr->a0 = 0;

    struct condition done;
    condition_init(&done, "done");
    int res = spawn_thread("forked", (void(*)(void))fork_func, &done, child_tfr);
    if(res < 0){
        return -ENOMEM;
    }
    thread_set_process(res, child);
    child->tid = res;
    condition_wait(&done);
    return pid;
    // for (int i = 0; i < NPROC; i++)
    // {
    //     if (proctab[i] == NULL)
    //     {
    //         struct process *proc = kcalloc(1, sizeof(struct process));
    //         for (int j = 0; j < NPROC; j++)
    //         {
    //             if (current_process()->uiotab[j] == NULL)
    //             {
    //                 proc->uiotab[j] = NULL;
    //             }
    //             else
    //             {
    //                 // proc->uiotab[j] = uio_addref(current_process()->uiotab[j]);
    //                 proc->uiotab[j] = current_process()->uiotab[j];
    //                 uio_addref(proc->uiotab[j]);
    //             }
    //         }
    //         proc->mtag = clone_active_mspace();
    //         struct trap_frame *child_tfr = kcalloc(1, sizeof(struct trap_frame));
    //         memcpy(child_tfr, tfr, sizeof(struct trap_frame));
    //         proc->tid = spawn_thread("newthr", (void *)&fork_func, NULL, child_tfr);
    //         thread_set_process(proc->tid, proc);
    //         proctab[i] = proc;
    //         return proc->tid;
    //     }
    // }
    // return -EINVAL;
}

/** \brief
 *
 *
 *  Discard memory space, close your associated uio, free the memory you're supposed to free.
 *
 *
 */
void process_exit(void) {
    // FIXME
    struct process* cur_process = running_thread_process();
    discard_active_mspace();

    int id = 0;
    for(int i = 0; i < NPROC; i++){
        if(proctab[i] == cur_process){
            id = i;
            break;
        }
    }

    for(int i = 0; i < NPROC; i++){
        if(cur_process->uiotab[i] != NULL){
            uio_close(cur_process->uiotab[i]);
        }
    }

    proctab[id] = NULL;

    running_thread_exit();

}

// INTERNAL FUNCTION DEFINITIONS
//

/**
 * \brief Builds the initial user stack for a new process.
 *
 * Builds the stack for a new process, including the argument vector (\p argv)
 * and the strings it points to. Note that \p argv must contain \p argc + 1
 * elements (the last one is a NULL pointer).
 *
 * Remember to round the final stack size up to a multiple of 16 bytes
 * (RISC-V ABI requirement).
 *
 * \param[in,out] stack  Pointer to the stack page (destination buffer).
 * \param[in]     argc   Number of arguments in \p argv.
 * \param[in]     argv   Array of argument pointers; length is \p argc+1 and
 *                       \p argv[argc] must be NULL.
 *
 * \return Size of the stack page on success; negative error code on failure.
 */
int build_stack(void* stack, int argc, char** argv) {
    size_t stksz, argsz;
    uintptr_t* newargv;
    char* p;
    int i;

    // We need to be able to fit argv[] on the initial stack page, so _argc_
    // cannot be too large. Note that argv[] contains argc+1 elements (last one
    // is a NULL pointer).

    if (PAGE_SIZE / sizeof(char*) - 1 < argc) return -ENOMEM;

    stksz = (argc + 1) * sizeof(char*);

    // Add the sizes of the null-terminated strings that argv[] points to.

    for (i = 0; i < argc; i++) {
        argsz = strlen(argv[i]) + 1;
        if (PAGE_SIZE - stksz < argsz) return -ENOMEM;
        stksz += argsz;
    }

    // Round up stksz to a multiple of 16 (RISC-V ABI requirement).

    stksz = ROUND_UP(stksz, 16);
    assert(stksz <= PAGE_SIZE);

    // Set _newargv_ to point to the location of the argument vector on the new
    // stack and set _p_ to point to the stack space after it to which we will
    // copy the strings. Note that the string pointers we write to the new
    // argument vector must point to where the user process will see the stack.
    // The user stack will be at the highest page in user memory, the address of
    // which is `(UMEM_END_VMA - PAGE_SIZE)`. The offset of the _p_ within the
    // stack is given by `p - newargv'.

    newargv = stack + PAGE_SIZE - stksz;
    p = (char*)(newargv + argc + 1);

    for (i = 0; i < argc; i++) {
        newargv[i] = (UMEM_END_VMA - PAGE_SIZE) + ((void*)p - (void*)stack);
        argsz = strlen(argv[i]) + 1;
        memcpy(p, argv[i], argsz);
        p += argsz;
    }

    newargv[argc] = 0;
    return stksz;
}

/**
 * \brief Function to be executed by the child process after fork.
 * This is a very beautiful function.
 * Tell the parent process that it is done with the trap frame, then jumps to user space (hint:
 * which function should we use?)
 *
 * \param[in] done  Pointer to a condition variable to signal parent
 * \param[in] tfr   Pointer to a trap frame
 *
 * \return NONE (very important, this is a hint)
 */
void fork_func(struct condition* done, struct trap_frame* tfr) {
    // FIXME
    // Ensure the child executes in its own memory space.
    // switch_mspace(current_process()->mtag);
    condition_broadcast(done);
    tfr->a0 = 0;
    trap_frame_jump(tfr, running_thread_stack_base());
}
