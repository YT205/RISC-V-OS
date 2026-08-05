/*! @file memory.c
    @brief Physical and virtual memory manager
    @copyright Copyright (c) 2024-2025 University of Illinois
    @license SPDX-License-identifier: NCSA

*/

#include <stdint.h>
#ifdef MEMORY_TRACE
#define TRACE
#endif

#ifdef MEMORY_DEBUG
#define DEBUG
#endif

#include "memory.h"

#include "conf.h"
#include "console.h"
#include "error.h"
#include "heap.h"
#include "misc.h"
#include "process.h"
#include "riscv.h"
#include "string.h"
#include "thread.h"

// COMPILE-TIME CONFIGURATION
//

// Minimum amount of memory in the initial heap block.

#ifndef HEAP_INIT_MIN
#define HEAP_INIT_MIN 256
#endif

// INTERNAL CONSTANT DEFINITIONS
//

#define MEGA_SIZE ((1UL << 9) * PAGE_SIZE)  // megapage size
#define GIGA_SIZE ((1UL << 9) * MEGA_SIZE)  // gigapage size

#define PTE_ORDER 3
#define PTE_CNT (1U << (PAGE_ORDER - PTE_ORDER))

#ifndef PAGING_MODE
#define PAGING_MODE RISCV_SATP_MODE_Sv39
#endif

#ifndef ROOT_LEVEL
#define ROOT_LEVEL 2
#endif

// IMPORTED GLOBAL SYMBOLS
//

// linker-provided (kernel.ld)
extern char _kimg_start[];
extern char _kimg_text_start[];
extern char _kimg_text_end[];
extern char _kimg_rodata_start[];
extern char _kimg_rodata_end[];
extern char _kimg_data_start[];
extern char _kimg_data_end[];
extern char _kimg_end[];

// EXPORTED GLOBAL VARIABLES
//

char memory_initialized = 0;

// INTERNAL TYPE DEFINITIONS
//

// We keep free physical pages in a linked list of _chunks_, where each chunk
// consists of several consecutive pages of memory. Initially, all free pages
// are in a single large chunk. To allocate a block of pages, we break up the
// smallest chunk on the list.

/**
 * @brief Section of consecutive physical pages. We keep free physical pages in a
 * linked list of chunks. Initially, all free pages are in a single large chunk. To
 * allocate a block of pages, we break up the smallest chunk in the list
 */
struct page_chunk {
    struct page_chunk *next;  ///< Next page in list
    unsigned long pagecnt;    ///< Number of pages in chunk
};

/**
 * @brief RISC-V PTE. RTDC (RISC-V docs) for what each of these fields means!
 */
struct pte {
    uint64_t flags : 8;
    uint64_t rsw : 2;
    uint64_t ppn : 44;
    uint64_t reserved : 7;
    uint64_t pbmt : 2;
    uint64_t n : 1;
};

// INTERNAL MACRO DEFINITIONS
//

#define VPN(vma) ((vma) / PAGE_SIZE)
#define VPN2(vma) ((VPN(vma) >> (2 * 9)) % PTE_CNT)
#define VPN1(vma) ((VPN(vma) >> (1 * 9)) % PTE_CNT)
#define VPN0(vma) ((VPN(vma) >> (0 * 9)) % PTE_CNT)

// The following macros test is a PTE is valid, global, or a leaf. The argument
// is a struct pte (*not* a pointer to a struct pte).

#define PTE_VALID(pte) (((pte).flags & PTE_V) != 0)
#define PTE_GLOBAL(pte) (((pte).flags & PTE_G) != 0)
#define PTE_LEAF(pte) (((pte).flags & (PTE_R | PTE_W | PTE_X)) != 0)

#define PT_INDEX(lvl, vpn) \
    (((vpn) & (0x1FF << (lvl * (PAGE_ORDER - PTE_ORDER)))) >> (lvl * (PAGE_ORDER - PTE_ORDER)))
// INTERNAL FUNCTION DECLARATIONS
//

static void ptab_reset(struct pte *ptab  // page table to reset
);

// static struct pte *ptab_clone(struct pte *ptab  // page table to clone
// );

// static void ptab_discard(struct pte *ptab  // page table to discard
// );

static void ptab_insert(struct pte *ptab,   // page table to modify
                        unsigned long vpn,  // virtual page number to insert
                        void *pp,           // pointer to physical page to insert
                        int rwxug_flags     // flags for inserted mapping
);

static void *ptab_remove(struct pte *ptab, unsigned long vpn);

// static void ptab_adjust(struct pte *ptab, unsigned long vpn, int rwxug_flags);

struct pte *ptab_fetch(struct pte *ptab, unsigned long vpn);

static inline mtag_t active_space_mtag(void);
static inline mtag_t ptab_to_mtag(struct pte *root, unsigned int asid);
static inline struct pte *mtag_to_ptab(mtag_t mtag);
static inline struct pte *active_space_ptab(void);

static inline void *pageptr(uintptr_t n);
static inline uintptr_t pagenum(const void *p);
static inline int wellformed(uintptr_t vma);

static inline struct pte leaf_pte(const void *pp, uint_fast8_t rwxug_flags);
static inline struct pte ptab_pte(const struct pte *pt, uint_fast8_t g_flag);
static inline struct pte null_pte(void);
int pt_empty(struct pte *pt_start);

// INTERNAL GLOBAL VARIABLES
//

static mtag_t main_mtag;

static struct pte main_pt2[PTE_CNT] __attribute__((section(".bss.pagetable"), aligned(4096)));

static struct pte main_pt1_0x80000[PTE_CNT]
    __attribute__((section(".bss.pagetable"), aligned(4096)));

static struct pte main_pt0_0x80000[PTE_CNT]
    __attribute__((section(".bss.pagetable"), aligned(4096)));

static struct page_chunk *free_chunk_list;

// EXPORTED FUNCTION DECLARATIONS
//

void memory_init(void) {
    const void *const text_start = _kimg_text_start;
    const void *const text_end = _kimg_text_end;
    const void *const rodata_start = _kimg_rodata_start;
    const void *const rodata_end = _kimg_rodata_end;
    const void *const data_start = _kimg_data_start;

    void *heap_start;
    void *heap_end;

    uintptr_t pma;
    const void *pp;

    trace("%s()", __func__);

    assert(RAM_START == _kimg_start);

    debug("           RAM: [%p,%p): %zu MB", RAM_START, RAM_END, RAM_SIZE / 1024 / 1024);
    debug("  Kernel image: [%p,%p)", _kimg_start, _kimg_end);

    // Kernel must fit inside 2MB megapage (one level 1 PTE)

    if (MEGA_SIZE < _kimg_end - _kimg_start) panic(NULL);

    // Initialize main page table with the following direct mapping:
    //
    //         0 to RAM_START:           RW gigapages (MMIO region)
    // RAM_START to _kimg_end:           RX/R/RW pages based on kernel image
    // _kimg_end to RAM_START+MEGA_SIZE: RW pages (heap and free page pool)
    // RAM_START+MEGA_SIZE to RAM_END:   RW megapages (free page pool)
    //
    // RAM_START = 0x80000000
    // MEGA_SIZE = 2 MB
    // GIGA_SIZE = 1 GB

    // Identity mapping of MMIO region as two gigapage mappings
    for (pma = 0; pma < RAM_START_PMA; pma += GIGA_SIZE)
        main_pt2[VPN2(pma)] = leaf_pte((void *)pma, PTE_R | PTE_W | PTE_G);

    // Third gigarange has a second-level subtable
    main_pt2[VPN2(RAM_START_PMA)] = ptab_pte(main_pt1_0x80000, PTE_G);

    // First physical megarange of RAM is mapped as individual pages with
    // permissions based on kernel image region.

    main_pt1_0x80000[VPN1(RAM_START_PMA)] = ptab_pte(main_pt0_0x80000, PTE_G);

    for (pp = text_start; pp < text_end; pp += PAGE_SIZE) {
        main_pt0_0x80000[VPN0((uintptr_t)pp)] = leaf_pte(pp, PTE_R | PTE_X | PTE_G);
    }

    for (pp = rodata_start; pp < rodata_end; pp += PAGE_SIZE) {
        main_pt0_0x80000[VPN0((uintptr_t)pp)] = leaf_pte(pp, PTE_R | PTE_G);
    }

    for (pp = data_start; pp < RAM_START + MEGA_SIZE; pp += PAGE_SIZE) {
        main_pt0_0x80000[VPN0((uintptr_t)pp)] = leaf_pte(pp, PTE_R | PTE_W | PTE_G);
    }

    // Remaining RAM mapped in 2MB megapages

    for (pp = RAM_START + MEGA_SIZE; pp < RAM_END; pp += MEGA_SIZE) {
        main_pt1_0x80000[VPN1((uintptr_t)pp)] = leaf_pte(pp, PTE_R | PTE_W | PTE_G);
    }

    // Enable paging; this part always makes me nervous.

    main_mtag = ptab_to_mtag(main_pt2, 0);
    csrw_satp(main_mtag);

    // Give the memory between the end of the kernel image and the next page
    // boundary to the heap allocator, but make sure it is at least
    // HEAP_INIT_MIN bytes.

    heap_start = _kimg_end;
    heap_end = (void *)ROUND_UP((uintptr_t)heap_start, PAGE_SIZE);

    if (heap_end - heap_start < HEAP_INIT_MIN) {
        heap_end += ROUND_UP(HEAP_INIT_MIN - (heap_end - heap_start), PAGE_SIZE);
    }

    if (RAM_END < heap_end) panic("out of memory");

    // Initialize heap memory manager

    heap_init(heap_start, heap_end);

    debug("Heap allocator: [%p,%p): %zu KB free", heap_start, heap_end,
          (heap_end - heap_start) / 1024);

    // FIXME: Initialize the free chunk list here
    
    free_chunk_list = (struct page_chunk *) heap_end;
    free_chunk_list->pagecnt = (RAM_END - heap_end) / PAGE_SIZE;
    free_chunk_list->next = NULL;

    // Allow supervisor to access user memory. We could be more precise by only
    // enabling supervisor access to user memory when we are explicitly trying
    // to access user memory, and disable it at other times. This would catch
    // bugs that cause inadvertent access to user memory (due to bugs).

    csrs_sstatus(RISCV_SSTATUS_SUM);

    memory_initialized = 1;
}

mtag_t active_mspace(void) { return active_space_mtag(); }

mtag_t switch_mspace(mtag_t mtag) {
    mtag_t prev;

    prev = csrrw_satp(mtag);
    sfence_vma();
    return prev;
}

void reset_active_mspace(void)
{
    struct pte *level_2_pte = active_space_ptab();
    for (int i = 0; i < PTE_CNT; i++)
    {
        if (!PTE_VALID(level_2_pte[i]) || PTE_GLOBAL(level_2_pte[i]))
        {
            continue;
        }
        struct pte *level_1_pte = (struct pte *)pageptr(level_2_pte[i].ppn);
        for (int j = 0; j < PTE_CNT; j++)
        {
            if (!PTE_VALID(level_1_pte[j]) || PTE_GLOBAL(level_1_pte[j]))
            {
                continue;
            }
            struct pte *level_0_pte = (struct pte *)pageptr(level_1_pte[j].ppn);
            for (int k = 0; k < PTE_CNT; k++)
            {
                if (!PTE_VALID(level_0_pte[k]) || PTE_GLOBAL(level_0_pte[k]))
                {
                    continue;
                }
                memset(pageptr(level_0_pte[k].ppn), 0, PAGE_SIZE);
                free_phys_page(pageptr(level_0_pte[k].ppn));
                level_0_pte[k] = null_pte();
                sfence_vma();
            }
            if (pt_empty(level_0_pte))
            {
                memset(level_0_pte, 0, PAGE_SIZE);
                free_phys_page(level_0_pte);
                level_1_pte[j] = null_pte();
                // free_phys_page(pageptr(level_1_pte[j].ppn));
                sfence_vma();
            }
        }
        if (pt_empty(level_1_pte))
        {
            memset(level_1_pte, 0, PAGE_SIZE);
            free_phys_page(level_1_pte);
            level_2_pte[i] = null_pte();
            sfence_vma();
        }
        // free_phys_page(pageptr(level_2_pte[i].ppn));
    }
    sfence_vma();
    return;
}


// void reset_active_mspace(void) {
//     mtag_t m = active_mspace();
//     struct pte *pt2 = mtag_to_ptab(m); // lvl 2 table

//     for (uintptr_t v2 = UMEM_START_VMA; v2 < UMEM_END_VMA; v2 += GIGA_SIZE) {
//         int idx2 = VPN2(v2);
//         struct pte e2 = pt2[idx2];

//         if (!PTE_VALID(e2) || PTE_LEAF(e2)) { // skip if chunk unused
//             continue;
//         }

//         struct pte *pt1 = pageptr(e2.ppn); // make sure to use pageptr (PTE stores PPN not pointer) // go down page lvl
//         uintptr_t v1_end = v2 + GIGA_SIZE;
//         if (v1_end > UMEM_END_VMA){
//             v1_end = UMEM_END_VMA;
//         }

//         for (uintptr_t v1 = v2; v1 < v1_end; v1 += MEGA_SIZE) {
//             int idx1 = VPN1(v1);
//             struct pte e1 = pt1[idx1];

//             if (!PTE_VALID(e1) || PTE_LEAF(e1)) { // skip if chunk unused
//                 continue;
//             }

//             struct pte *pt0 = pageptr(e1.ppn); // go down one lvl

//             uintptr_t v0_end = v1 + MEGA_SIZE;
//             if (v0_end > UMEM_END_VMA){
//                 v0_end = UMEM_END_VMA;
//             }
//             for (uintptr_t v0 = v1; v0 < v0_end; v0 += PAGE_SIZE) {
//                 int idx0 = VPN0(v0);
//                 struct pte *leaf = &pt0[idx0];

//                 if (!PTE_VALID(*leaf) || !PTE_LEAF(*leaf)) {
//                     continue;
//                 }

//                 void *pp = pageptr(leaf->ppn); // start address of 4KB chunk

//                 if (!PTE_GLOBAL(*leaf)) { // free non-global chunks in usr mem
//                     free_phys_page(pp);
//                 }

//                 *leaf = null_pte();
//             }
//         }
//     }
// }


mtag_t discard_active_mspace(void) {
    // mtag_t prev_space_mtag = active_mspace();
    // if (prev_space_mtag  == main_mtag) {
    //     return prev_space_mtag ;
    // }
    // reset_active_mspace();
    // csrw_satp(main_mtag);
    // return prev_space_mtag;
    reset_active_mspace();
    switch_mspace(main_mtag);
    return main_mtag;
}

mtag_t clone_active_mspace(void)
{
    void *pp2;
    void *pp1;
    void *pp0;
    void *leaf_page;
    struct pte *level_2_pte = active_space_ptab();
    mtag_t new_mtag;

    pp2 = alloc_phys_page();
    memset(pp2, 0, PAGE_SIZE);
    struct pte *new_main_pte = (struct pte *)pp2;
    new_mtag = ptab_to_mtag(new_main_pte, 0);

    for (int i = 0; i < PTE_CNT; i++)
    {
        if (!PTE_VALID(level_2_pte[i]))
        {
            new_main_pte[i] = null_pte();
            continue;
        }
        else if (PTE_GLOBAL(level_2_pte[i]))
        {
            new_main_pte[i] = level_2_pte[i];
            continue;
        }
        else
        {
            pp1 = alloc_phys_page();
            memset(pp1, 0, PAGE_SIZE);
            new_main_pte[i] = ptab_pte((struct pte *)pp1, 0);
        }
        struct pte *level_1_pte = (struct pte *)pageptr(level_2_pte[i].ppn);
        if (level_1_pte == NULL)
        {
            continue;
        }
        struct pte *new_level_1_pte = (struct pte *)pageptr(new_main_pte[i].ppn);
        for (int j = 0; j < PTE_CNT; j++)
        {

            if (!PTE_VALID(level_1_pte[j]))
            {
                level_1_pte[j] = null_pte();
                continue;
            }
            pp0 = alloc_phys_page();
            memset(pp0, 0, PAGE_SIZE);
            new_level_1_pte[j] = ptab_pte((struct pte *)pp0, 0);
            struct pte *level_0_pte = (struct pte *)pageptr(level_1_pte[j].ppn);
            if (level_0_pte == NULL)
            {
                continue;
            }
            struct pte *new_level_0_pte = (struct pte *)pageptr(new_level_1_pte[j].ppn);

            for (int k = 0; k < PTE_CNT; k++)
            {
                if (!PTE_VALID(level_0_pte[k]))
                {
                    level_0_pte[k] = null_pte();
                    continue;
                }
                leaf_page = alloc_phys_page();
                memset(leaf_page, 0, PAGE_SIZE);
                memcpy(leaf_page, pageptr(level_0_pte[k].ppn), PAGE_SIZE);
                new_level_0_pte[k] = leaf_pte(leaf_page, level_0_pte[k].flags);
                sfence_vma();
            }
            sfence_vma();
        }
        sfence_vma();
    }
    return new_mtag;
}

// mtag_t clone_active_mspace(void) {//create helper function to get leaf pte and allocate pages along the way
//     // FIXME
//     struct pte *l2_src = active_space_ptab();
//     struct pte *l2_new = alloc_phys_page();
//     if (l2_new == NULL) {
//         return 0;
//     }

//     // Copy entire root page table so kernel mappings are preserved
//     memcpy(l2_new, l2_src, PAGE_SIZE);

//     // deep-copy the user region
//     for (uintptr_t v2 = UMEM_START_VMA; v2 < UMEM_END_VMA; v2 += GIGA_SIZE) {
//         int idx2 = VPN2(v2);
//         struct pte src2 = l2_src[idx2];

//         if (!PTE_VALID(src2) || PTE_LEAF(src2)) { // skip unused part of user region
//             l2_new[idx2] = null_pte();
//             continue;
//         }

//         struct pte *src_pt1 = pageptr(src2.ppn);

//         // Allocate L1 table for child (subtree)
//         struct pte *l1_new = alloc_phys_page();
//         if (l1_new == NULL) {
//             return 0;
//         }
        
//         ptab_reset(l1_new);

//         // Hook L1 into child L2
//         l2_new[idx2] = ptab_pte(l1_new, src2.flags & PTE_G);

//         uintptr_t v2_end = v2 + GIGA_SIZE;
//         for (uintptr_t v1 = v2; v1 < v2_end; v1 += MEGA_SIZE) {
//             int idx1 = VPN1(v1);
//             struct pte src1 = src_pt1[idx1];

//             if (!PTE_VALID(src1) || PTE_LEAF(src1)) {// skip unused parts of user region
//                 l1_new[idx1] = null_pte();
//                 continue;
//             }

//             struct pte *src_pt0 = pageptr(src1.ppn);// parents L0 table

//             struct pte *l0_new = alloc_phys_page();
//             if (!l0_new) {
//                 return 0;
//             }
//             ptab_reset(l0_new);
//             l1_new[idx1] = ptab_pte(l0_new, 0);

//             uintptr_t v0_end = v1 + MEGA_SIZE;
//             for (uintptr_t v0 = v1; v0 < v0_end; v0 += PAGE_SIZE) {
//                 int idx0 = VPN0(v0);
//                 struct pte src0 = src_pt0[idx0];

//                 if (!PTE_VALID(src0) || !PTE_LEAF(src0)) {// skip unused parts of user region
//                     continue;
//                 }

//                 void *new_lp = alloc_phys_page(); // new pysical page for child
//                 if (new_lp == 0) {
//                     return 0;
//                 }
//                 // copy data from parent page
//                 void *src_lp = pageptr(src0.ppn);
//                 memcpy(new_lp, src_lp, PAGE_SIZE);

//                 l0_new[idx0] = leaf_pte(new_lp, src0.flags & (PTE_R | PTE_W | PTE_X | PTE_U));
//                 sfence_vma();
//             }
//             sfence_vma();
//         }
//         sfence_vma();
//     }

//     return ptab_to_mtag(l2_new, 0);
// }

// static struct pte *ptab_clone(struct pte *src_ptab)
// {
//     struct pte *dst_ptab = alloc_phys_page();
//     if (!dst_ptab) panic("ptab_clone: out of memory");
//     ptab_reset(dst_ptab);

//     for (int i = 0; i < PTE_CNT; i++) {
//         struct pte e = src_ptab[i];

//         if (!PTE_VALID(e)) continue;

//         if (PTE_LEAF(e)) {
//             if (PTE_GLOBAL(e)) {
//                 dst_ptab[i] = e;
//             } else {
//                 void *old_pp = pageptr(e.ppn);
//                 void *new_pp = alloc_phys_page();
//                 if (!new_pp) panic("ptab_clone: out of memory");
//                 memcpy(new_pp, old_pp, PAGE_SIZE);
//                 uint_fast8_t flags = e.flags & (PTE_R | PTE_W | PTE_X | PTE_U);
//                 dst_ptab[i] = leaf_pte(new_pp, flags);
//             }
//         } else {
//             struct pte *child = pageptr(e.ppn);
//             if (PTE_GLOBAL(e)) {
//                 dst_ptab[i] = e;
//             } else {
//                 struct pte *new_child = ptab_clone(child);
//                 uint_fast8_t g = e.flags & PTE_G;
//                 dst_ptab[i] = ptab_pte(new_child, g);
//             }
//         }
//     }

//     return dst_ptab;
// }

// mtag_t clone_active_mspace(void)
// {
//     struct pte *src_root = active_space_ptab();
//     struct pte *new_root = alloc_phys_page();
//     if (!new_root) panic("clone_active_mspace: out of memory");
//     ptab_reset(new_root);

//     for (int i = 0; i < PTE_CNT; i++) {
//         struct pte e = src_root[i];

//         if (!PTE_VALID(e)) continue;

//         if (PTE_LEAF(e)) {
//             new_root[i] = e;
//         } else {
//             struct pte *child = pageptr(e.ppn);
//             if (PTE_GLOBAL(e)) {
//                 new_root[i] = e;
//             } else {
//                 struct pte *new_child = ptab_clone(child);
//                 uint_fast8_t g = e.flags & PTE_G;
//                 new_root[i] = ptab_pte(new_child, g);
//             }
//         }
//     }

//     unsigned int asid = 0;
//     return ptab_to_mtag(new_root, asid);
// }



// The map_page() function maps a single page into the active address space at
// the specified address. The map_range() function maps a range of contiguous
// pages into the active address space. Note that map_page() is a special case
// of map_range(), so it can be implemented by calling map_range(). Or
// map_range() can be implemented by calling map_page() for each page in the
// range. The current implementation does the latter.

// We currently map 4K pages only. At some point it may be disirable to support
// mapping megapages and gigapages.

void *map_page(uintptr_t vma, void *pp, int rwxug_flags) {
    // FIXME
    if(free_chunk_list == NULL) {
        return NULL;
    }
    // if(vma % PAGE_SIZE != 0) {
    //     return NULL;
    // }
    if (!wellformed(vma)) {
        return NULL;
    }

    struct pte * active_ptab = active_space_ptab();
    struct pte *existing_pte = ptab_fetch(active_ptab, VPN(vma));

    if (existing_pte != NULL && PTE_VALID(*existing_pte)) {
        return NULL;
    }

    ptab_insert(active_ptab, VPN(vma), pp, rwxug_flags);

    return (void *)vma;
}

void *map_range(uintptr_t vma, size_t size, void *pp, int rwxug_flags) {
    // FIXME
    for(size_t offset = 0; offset < size; offset += PAGE_SIZE) {
        if(map_page(vma + offset, pp + offset, rwxug_flags) == NULL) {
            return NULL;
        }
    }
    return (void *)vma;
}

void *alloc_and_map_range(uintptr_t vma, size_t size, int rwxug_flags) {
    // FIXME
    for(size_t offset = 0; offset < size; offset += PAGE_SIZE) {
        void * pp = alloc_phys_page();
        if(pp == NULL) {
            return NULL;
        }
        if(map_page(vma + offset, pp, rwxug_flags) == NULL) {
            return NULL;
        }
    }
    return (void *)vma;
}

void set_range_flags(const void *vp, size_t size, int rwxug_flags) {
    // FIXME
    for(size_t offset = 0; offset < size; offset += PAGE_SIZE) {
        struct pte * pte = ptab_fetch(active_space_ptab(), VPN((uintptr_t)vp + offset));
        if(pte == NULL || !PTE_LEAF(*pte)) {
            continue;
        }
        pte->flags = (pte->flags & ~(PTE_R | PTE_W | PTE_X | PTE_U)) | rwxug_flags;
    }
    return;
}

void unmap_and_free_range(void *vp, size_t size) {
    // FIXME
    for(size_t offset = 0; offset < size; offset += PAGE_SIZE) {
        void * pp = ptab_remove(active_space_ptab(), VPN((uintptr_t)vp + offset));
        if(pp != NULL) {
            free_phys_page(pp);
        }
    }
    return;
}

int validate_vptr(const void *vp, size_t len, int rwxug_flags) {
    // FIXME
    if(wellformed((uintptr_t)vp) == 0 || wellformed((uintptr_t)vp + len - 1) == 0) {
        return -EINVAL;
    }
    for(size_t offset = 0; offset < len; offset += PAGE_SIZE) {
        struct pte * pte = ptab_fetch(active_space_ptab(), VPN((uintptr_t)vp + offset));
        if(pte == NULL || !PTE_LEAF(*pte)) {
            return -EINVAL;
        }
        if((rwxug_flags & PTE_R) && !(pte->flags & PTE_R)) {
            return -EINVAL;
        }
        if((rwxug_flags & PTE_W) && !(pte->flags & PTE_W)) {
            return -EINVAL;
        }
        if((rwxug_flags & PTE_X) && !(pte->flags & PTE_X)) {
            return -EINVAL;
        }
        if((rwxug_flags & PTE_U) && !(pte->flags & PTE_U)) {
            return -EINVAL;
        }
    }
    return 0;
}

int validate_vstr(const char *vs, int rug_flags) {
    // FIXME
    if(wellformed((uintptr_t)vs) == 0) {
        return -EINVAL;
    }
    if(vs == NULL){
        return -EINVAL;
    }
    const char* cur = vs;
    int len = 0;
    while(*cur != '\0'){
        len += 1;
        cur += 1;
    }
    if(wellformed((uintptr_t)cur) == 0) {
        return -EINVAL;
    }
    struct pte * pte = ptab_fetch(active_space_ptab(), VPN((uintptr_t)vs));
    if(pte == NULL || !PTE_LEAF(*pte)) {
        return -EINVAL;
    }
    return 0;
}

void *alloc_phys_page(void) {
    // FIXME
    return alloc_phys_pages(1);
}

void free_phys_page(void *pp) {
    // FIXME
    free_phys_pages(pp, 1);
    return;
}

void *alloc_phys_pages(unsigned int cnt) {
    // FIXME
    struct page_chunk* cur_chunk = free_chunk_list;
    struct page_chunk* prev_chunk = NULL;
    // kprintf("Physical Address of free chunk list: %x\n", free_chunk_list);
    // kprintf("Pages left: %d\n", free_phys_page_count());
    
    while(cur_chunk){
        if(cur_chunk->pagecnt > cnt){
            struct page_chunk *nxt = cur_chunk->next;
            unsigned long pagecnt = cur_chunk->pagecnt - cnt;

            struct page_chunk * ret_chunk = cur_chunk;
            memset(ret_chunk, 0, PAGE_SIZE * cnt);
            cur_chunk += (PAGE_SIZE * cnt)/sizeof(struct page_chunk);
            cur_chunk->next = nxt;
            cur_chunk->pagecnt = pagecnt;

            if(prev_chunk == NULL){
                free_chunk_list = cur_chunk;
            }else{
                prev_chunk->next = cur_chunk;
            }
            return ret_chunk;
        }else if(cur_chunk->pagecnt == cnt){
            struct page_chunk *nxt = cur_chunk->next;
            struct page_chunk * ret_chunk = cur_chunk;
            memset(ret_chunk, 0, PAGE_SIZE * cnt);
            if(prev_chunk == NULL){
                free_chunk_list = nxt;
            }else{
                prev_chunk->next = nxt;
            }
            return ret_chunk;
        }
        prev_chunk = cur_chunk;
        cur_chunk = cur_chunk->next;
    }
    return NULL;
}

void free_phys_pages(void *pp, unsigned int cnt) {
    // FIXME
    //note worry about edge case where pp wants to free more chuncks than it can before bleeding into next free chunck
    struct page_chunk * cur = free_chunk_list;
    while(cur){
        if((void*)pp < (void*)cur){
            // kprintf("Freeing at head\n");
            struct page_chunk * new_chunk = (struct page_chunk *)pp;
            new_chunk->next = cur;
            new_chunk->pagecnt = cnt;
            free_chunk_list = new_chunk;
            break;
        }else if(cur->next && ((void*)cur < (void*)pp && (void*)cur->next > (void*)pp)){
            struct page_chunk * new_chunk = (struct page_chunk *)pp;
            new_chunk->next = cur->next;
            cur->next = new_chunk;
            new_chunk->pagecnt = cnt;
            break;
        }else if(cur->next == NULL){
            struct page_chunk * new_chunk = (struct page_chunk *)pp;
            new_chunk->next = NULL;
            cur->next = new_chunk;
            new_chunk->pagecnt = cnt;
            break;
        }
        cur = cur->next;
    }
    return;
}

unsigned long free_phys_page_count(void) {
    // FIXME
    struct page_chunk * curr = free_chunk_list;
    unsigned long total = 0;
    while(curr != NULL) {
        total += curr->pagecnt;
        curr = curr->next;
    }
    return total;
}

int handle_umode_page_fault(struct trap_frame *tfr, uintptr_t vma) {
    // FIXME
    // kprintf("Handling user mode page fault at address: %x\n", vma);
    uintptr_t new_page = (uintptr_t)map_page(vma, alloc_phys_page(), PTE_R | PTE_W | PTE_U | PTE_X );
    if((void* )new_page != NULL){
        return 1;
    }
    return 0;  // no handled
}

/**
 * @brief Reads satp to retrieve tag for active memory space
 * @return Tag for active memory space
 */
mtag_t active_space_mtag(void) { return csrr_satp(); }

/**
 * @brief Constructs tag from page table address and address space identifier
 * @param ptab Pointer to page table to use in tag
 * @param asid Address space identifier to use in tag
 * @return Memory tag formed from paging mode, page table address, and ASID
 */
static inline mtag_t ptab_to_mtag(struct pte *ptab, unsigned int asid) {
    return (((unsigned long)PAGING_MODE << RISCV_SATP_MODE_shift) |
            ((unsigned long)asid << RISCV_SATP_ASID_shift) | pagenum(ptab) << RISCV_SATP_PPN_shift);
}

/**
 * @brief Retrives a page table address from a tag
 * @param mtag Tag to extract page table address from
 * @return Pointer to page table retrieved from tag
 */
static inline struct pte *mtag_to_ptab(mtag_t mtag) { return (struct pte *)((mtag << 20) >> 8); }

/**
 * @brief Returns the address of the page table corresponding to the active memory space
 * @return Pointer to page table extracted from active memory space tag
 */
static inline struct pte *active_space_ptab(void) { return mtag_to_ptab(active_space_mtag()); }

/**
 * @brief Constructs a physical pointer from a physical page number
 * @param n Physical page number to derive physical pointer from
 * @return Pointer to memory corresponding to physical page
 */
static inline void *pageptr(uintptr_t n) { return (void *)(n << PAGE_ORDER); }

/**
 * @brief Constructs a physical page number from a pointer
 * @param p Pointer to derive physical page number from
 * @return Physical page number corresponding to pointer
 */
static inline unsigned long pagenum(const void *p) { return (unsigned long)p >> PAGE_ORDER; }

/**
 * @brief Checks if bits 63:38 of passed virtual memory address are all 1 or all 0
 * @param vma Virtual memory address to check well-formedness of
 * @return 1 if pointer is well-formed, 0 otherwise
 */
static inline int wellformed(uintptr_t vma) {
    // Address bits 63:38 must be all 0 or all 1
    uintptr_t const bits = (intptr_t)vma >> 38;
    return (!bits || !(bits + 1));
}

/**
 * @brief Constructs a page table entry corresponding to a leaf
 * @details For our purposes, a leaf PTE has the A, D, and V flags set
 * @param pp Physical address to set physical page number of PTE from
 * @param rwxug_flags Flags to set on PTE
 * @return PTE initialized with proper flags and PPN
 */
static inline struct pte leaf_pte(const void *pp, uint_fast8_t rwxug_flags) {
    return (struct pte){.flags = rwxug_flags | PTE_A | PTE_D | PTE_V, .ppn = pagenum(pp)};
}

/**
 * @brief Constructs a page table entry corresponding to a page table
 * @param pt Physical address to set physical page number of PTE from
 * @param g_flag Flags to set on PTE (should either be G flag or nothing)
 * @return PTE initialized with proper flags and PPN
 */
static inline struct pte ptab_pte(const struct pte *pt, uint_fast8_t g_flag) {
    return (struct pte){.flags = g_flag | PTE_V, .ppn = pagenum(pt)};
}

/**
 * @brief Returns an empty pte
 * @return An empty pte
 */
static inline struct pte null_pte(void) { return (struct pte){}; }

struct pte *ptab_fetch(struct pte *ptab, unsigned long vpn) {
    struct pte *cur_ptab = ptab;
    for(int level = ROOT_LEVEL; level > 0; level--) {
        struct pte pte = cur_ptab[PT_INDEX(level, vpn)];
        if(!PTE_VALID(pte) || PTE_LEAF(pte)) {
            return NULL;
        }
        cur_ptab = pageptr(pte.ppn);
    }
    struct pte *final_pte = &cur_ptab[PT_INDEX(0, vpn)];
    if(!PTE_VALID(*final_pte) || !PTE_LEAF(*final_pte)) {
        return NULL;
    }
    return final_pte;
}

static void *ptab_remove(struct pte *ptab, unsigned long vpn) {
    struct pte *cur_ptab = ptab;
    for(int level = ROOT_LEVEL; level > 0; level--) {
        struct pte pte = cur_ptab[PT_INDEX(level, vpn)];
        if(!PTE_VALID(pte) || PTE_LEAF(pte)) {
            return NULL;
        }
        cur_ptab = pageptr(pte.ppn);
    }
    struct pte *final_pte = &cur_ptab[PT_INDEX(0, vpn)];
    if(!PTE_VALID(*final_pte) || !PTE_LEAF(*final_pte)) {
        return NULL;
    }
    void *pp = pageptr(final_pte->ppn);
    *final_pte = null_pte();
    return pp;
}

static void ptab_reset(struct pte *ptab) {
    memset(ptab, 0, PAGE_SIZE);
}

static void ptab_insert(struct pte *ptab, unsigned long vpn, void *pp, int rwxug_flags) {
    struct pte *cur_ptab = ptab;
    for(int level = ROOT_LEVEL; level > 0; level--) {
        struct pte *pte = &cur_ptab[PT_INDEX(level, vpn)];
        if(!PTE_VALID(*pte)) {
            struct pte *new_ptab = alloc_phys_page();
            ptab_reset(new_ptab);
            *pte = ptab_pte(new_ptab, 0);
        } else if(PTE_LEAF(*pte)) {
            // Trying to insert into an already-mapped page
            return;
        }
        cur_ptab = pageptr(pte->ppn);
    }
    struct pte *final_pte = &cur_ptab[PT_INDEX(0, vpn)];
    *final_pte = leaf_pte(pp, rwxug_flags);
    return;
}

int pt_empty(struct pte *pt_start)
{
    for (int i = 0; i < PTE_CNT; i++)
    {
        if (PTE_VALID(pt_start[i]))
        {
            return 0;
        }
    }
    return 1;
}