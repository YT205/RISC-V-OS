# RISC-V Operating System

A Unix-inspired operating system built from scratch for **64-bit RISC-V**, featuring virtual memory, preemptive multitasking, process management, a custom filesystem, device drivers, system calls, and a functional command-line shell.

This project was developed as part of **ECE 391 / Operating Systems coursework at the University of Illinois Urbana-Champaign** and explores the core mechanisms used by modern operating systems at the kernel level.

## Features

### Virtual Memory

* Implemented **Sv39 three-level page tables** for 64-bit RISC-V
* Created separate virtual address spaces for user processes
* Managed user/kernel memory mappings and page permissions
* Handled page allocation, mapping, and process memory initialization
* Supported protected transitions between **user mode and supervisor mode**

### Processes & Preemptive Multitasking

* Implemented process creation and execution
* Added **timer-interrupt-driven preemptive scheduling**
* Supported multiple concurrent processes
* Implemented context switching between processes
* Managed process control structures, stacks, and execution state
* Supported process termination and resource cleanup

### System Calls

Implemented a syscall interface allowing user programs to safely request kernel services, including operations for:

* Process execution
* Process termination
* File access
* Reading and writing
* Device interaction
* Memory management

System calls transition execution from user mode into the kernel through RISC-V traps before safely returning control to the application.

### Shell

Built a Unix-style command-line shell supporting:

* Program execution
* Command-line arguments
* Input/output redirection
* Pipes
* Multiple user-space utilities

Example commands include:

```bash
echo Hello World
ls
cat file.txt
wc file.txt
```

The shell can also connect programs using pipes and redirection:

```bash
cat file.txt | wc
```

### KTFS Filesystem

Implemented support for a custom filesystem (**KTFS**) with hierarchical block addressing.

The filesystem supports:

* File lookup
* File reads
* Directory traversal
* Direct blocks
* Indirect blocks
* Doubly indirect blocks

This design allows the filesystem to efficiently support both small and larger files.

### Device Drivers & Interrupts

Implemented kernel-level interfaces for hardware and virtualized devices, including:

* UART
* Timer
* VirtIO devices
* Interrupt handling
* Device abstraction

Interrupts are routed through the kernel's trap-handling infrastructure and used for both hardware interaction and preemptive task scheduling.

### User-Space Programs

Implemented and supported several user-space utilities, including:

* `echo`
* `cat`
* `ls`
* `wc`
* `date`
* Shell

Programs execute outside the kernel in RISC-V user mode and interact with kernel resources exclusively through system calls.

## Key Concepts Implemented

This project provided hands-on experience with several low-level systems concepts:

* RISC-V privilege levels
* Kernel/user isolation
* Virtual memory and address translation
* Sv39 page tables
* Trap and interrupt handling
* Context switching
* Preemptive scheduling
* Process lifecycle management
* System call interfaces
* Filesystem block addressing
* Device drivers
* Synchronization and shared kernel state
* ELF executable loading
* Shell execution, pipes, and redirection

## Technologies

* **C**
* **RISC-V Assembly**
* **RISC-V 64-bit architecture**
* **QEMU**
* **GDB**
* **GNU Make**
* **Git**

## Running the OS

The operating system runs on a virtualized **64-bit RISC-V environment using QEMU**.

Build the project:

```bash
make
```

Run the operating system:

```bash
make run
```

For debugging, the kernel can be launched through QEMU and inspected using GDB.

> Build and run commands may vary depending on the development environment and project configuration.

## Project Structure

A typical organization of the codebase includes:

```text
.
├── kernel/          # Core kernel functionality
├── user/            # User-space applications
├── memory/          # Virtual memory and page management
├── process/         # Processes and scheduling
├── filesystem/      # KTFS implementation
├── device/          # Device drivers
├── syscall/         # System call interface
├── trap/            # Interrupt and exception handling
└── Makefile
```

> The exact directory structure may differ from the organization of this repository.

## What I Learned

Building this operating system provided practical experience with the boundary between software and hardware and demonstrated how higher-level abstractions such as processes, files, and programs are constructed from lower-level mechanisms.

Some of the most significant challenges included:

* Designing safe transitions between user and kernel mode
* Managing independent process address spaces
* Implementing Sv39 virtual memory
* Preserving CPU state during context switches
* Building preemptive scheduling around timer interrupts
* Loading and executing user programs
* Implementing multi-level filesystem block traversal
* Coordinating interactions between processes, memory, devices, and the filesystem

The project strengthened my understanding of operating-system internals, embedded systems, computer architecture, and low-level debugging.

## Disclaimer

This repository is intended for **portfolio and educational purposes**.

If this project originated from coursework, current students should follow their institution's academic integrity policies and should not copy or submit any portion of this code as their own work.

