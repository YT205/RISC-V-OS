/*! @file elf.c‌‌‍‍‌‍⁠‌‌​‌‌‌⁠‍‌‌​⁠‍‌‌‌‍​⁠‍‌‌‍⁠​‌‌‍‌​⁠​‍‌‌‌‌‌⁠‍‍‌​⁠⁠‌‌‌​‌​‌‍‌‍‌‍‌‌‍‍​⁠​⁠‌​‍‍‌⁠‌‍‌‍‌​‌‌‍​‌​​‍‌‍‌‍‌​⁠‍‌‍‍‍‌​​‌​⁠⁠‌
    @brief ELF file loader
    @copyright Copyright (c) 2024-2025 University of Illinois
    @license SPDX-License-identifier: NCSA

*/

#ifdef ELF_TRACE
#define TRACE
#endif

#ifdef ELF_DEBUG
#define DEBUG
#endif

#include "elf.h"

#include <stdint.h>

#include "conf.h"
#include "error.h"
#include "memory.h"
#include "misc.h"
#include "string.h"
#include "uio.h"
#include "console.h"

// Offsets into e_ident

#define EI_CLASS 4
#define EI_DATA 5
#define EI_VERSION 6
#define EI_OSABI 7
#define EI_ABIVERSION 8
#define EI_PAD 9

// ELF header e_ident[EI_CLASS] values

#define ELFCLASSNONE 0
#define ELFCLASS32 1
#define ELFCLASS64 2

// ELF header e_ident[EI_DATA] values

#define ELFDATANONE 0
#define ELFDATA2LSB 1
#define ELFDATA2MSB 2

// ELF header e_ident[EI_VERSION] values

#define EV_NONE 0
#define EV_CURRENT 1

// ELF header e_type values

enum elf_et { ET_NONE = 0, ET_REL, ET_EXEC, ET_DYN, ET_CORE };

/*! @struct elf64_ehdr
    @brief ELF header struct
*/
struct elf64_ehdr {
    unsigned char e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
};

/*! @enum elf_pt
    @brief Program header p_type values
*/
enum elf_pt { PT_NULL = 0, PT_LOAD, PT_DYNAMIC, PT_INTERP, PT_NOTE, PT_SHLIB, PT_PHDR, PT_TLS };

// Program header p_flags bits

#define PF_X 0x1
#define PF_W 0x2
#define PF_R 0x4

/*! @struct elf64_phdr
    @brief Program header struct
*/
struct elf64_phdr {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
};

// ELF header e_machine values (short list)

#define EM_RISCV 243
/**
 * \brief Validates and loads an ELF file into memory.
 *
 * This function validates an ELF file, then loads its contents into memory,
 * returning the start of the entry point through \p eptr.
 *
 * The loader processes only program header entries of type `PT_LOAD`. The layouts
 * of structures and magic values can be found in the Linux ELF header file
 * `<uapi/linux/elf.h>`
 * The implementation should ensure that all loaded sections of the program are
 * mapped within the memory range `0x80100000` to `0x81000000`.
 *
 * Let's do some reading! The following documentation will be very helpful!
 * [Helpful doc](https://linux.die.net/man/5/elf)
 * Good luck!
 * [Educational video](https://www.youtube.com/watch?v=dQw4w9WgXcQ)
 *
 * \param[in]  uio  Pointer to an user I/O corresponding to the ELF file.
 * \param[out] eptr   Double pointer used to return the ELF file's entry point.
 *
 * \return 0 on success, or a negative error code on failure.
 */
int elf_load(struct uio* uio, void (**eptr)(void)) {
    // FIXME
    struct elf64_ehdr ehdr;
    int result;
    uint64_t pos = 0;
    result = uio_read(uio, &ehdr, sizeof(ehdr));

    if (result < 0) {
        return -1;
    }
    if(ehdr.e_ident[0] != 0x7F || ehdr.e_ident[1] != 0x45 || 
        ehdr.e_ident[2] != 0x4c || ehdr.e_ident[3] != 0x46){
        return -2;
    }
    if(ehdr.e_ident[EI_CLASS] != ELFCLASS64 || ehdr.e_ident[EI_DATA] != ELFDATA2LSB || 
        ehdr.e_ident[EI_VERSION] != EV_CURRENT){
        return -3;
    }
    if(ehdr.e_type != ET_EXEC){
        return -4;
    }
    if(ehdr.e_machine != EM_RISCV){
        return -5;
    }
    if(ehdr.e_version != EV_CURRENT){
        return -6;
    }
    if((void *)ehdr.e_entry == NULL){
        return -12;
    }
    //ehdr.e_phoff != sizeof(ehdr) || 
    if(ehdr.e_phentsize != sizeof(struct elf64_phdr) ||
        ehdr.e_phnum == 0){
        return -7;
    }

    // if(ehdr.e_shoff != 0 || ehdr.e_shentsize != 0 ||
    //     ehdr.e_shnum != 0 || ehdr.e_shstrndx != 0){
    //     return -8;
    // }
    
    // if(ehdr.e_flags != 0){
    //     return -9;
    // }
    if(ehdr.e_ehsize != sizeof(ehdr)){
        return -10;
    }

    *eptr = (void *)ehdr.e_entry;

    struct elf64_phdr phdr;

    pos = sizeof(ehdr);
    // uio_cntl(uio, FCNTL_SETPOS, &pos);

    for(int i = 0; i < ehdr.e_phnum; i++){
        result = uio_read(uio, &phdr, sizeof(phdr));

        if (result < 0) {
            return -11;
        }

        if(phdr.p_type == PT_LOAD){
            if(phdr.p_vaddr < UMEM_START_VMA || 
                (phdr.p_vaddr + phdr.p_memsz) > UMEM_END_VMA){
                return -13;
            }
            // kprintf("Loading segment at vaddr: %x\n", phdr.p_vaddr);
            // kprintf("Memsz: %d; Filesz: %d\n", phdr.p_memsz, phdr.p_filesz);
            uintptr_t pages = (uintptr_t)alloc_phys_pages((phdr.p_memsz + PAGE_SIZE - 1) / PAGE_SIZE);
            // kprintf("Allocated %d pages at %x\n", (phdr.p_memsz + PAGE_SIZE - 1) / PAGE_SIZE, pages);
            map_range(phdr.p_vaddr, phdr.p_memsz, (void *)pages, PTE_W | PTE_R | PTE_U);

            uio_cntl(uio, FCNTL_SETPOS, (uint64_t*)&phdr.p_offset); 
            // kprintf("Set uio pos to: %x\n", phdr.p_offset);
            uio_read(uio, (void*)phdr.p_vaddr, phdr.p_filesz);

            if(phdr.p_memsz > phdr.p_filesz){
                memset((void*)(phdr.p_vaddr + phdr.p_filesz), 0, phdr.p_memsz - phdr.p_filesz);
            }
            //set to pheader flags
            uint64_t pte_flags = PTE_U;
            if (phdr.p_flags & PF_R) pte_flags |= PTE_R;
            if (phdr.p_flags & PF_W) pte_flags |= PTE_W;
            if (phdr.p_flags & PF_X) pte_flags |= PTE_X;
            set_range_flags((void *)phdr.p_vaddr, phdr.p_memsz, pte_flags);
        }

        pos += sizeof(phdr);
        uio_cntl(uio, FCNTL_SETPOS, &pos);
    }
    return 0;
}