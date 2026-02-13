# Operating Systems Course Projects

This repository contains a collection of projects implemented during the Operating Systems course (CS 342301) at National Tsing Hua University (NTHU). 

The projects involve modifying the **xv6-riscv** kernel to implement core OS functionalities including system calls, process scheduling, virtual memory management, and file systems. Additionally, it includes a multithreaded programming assignment using **Pthreads**.

## Tech Stack
- **Kernel:** xv6 (RISC-V)
- **Languages:** C, C++, Assembly (RISC-V)
- **Tools:** QEMU, GDB, Make, Docker
- **Environment:** Linux

---

## Project Highlights

### [MP1: System Calls](MP1-SystemCalls/)
**Goal:** Understand the interface between user programs and the kernel by implementing new system calls.
- **Trace System Call:** Implemented `trace(mask)` to debug and monitor specific system calls executed by a process. Modified `proc` structure to track trace masks and hooked into `syscall()`.
- **Sysinfo:** Created a `sysinfo` system call to collect global system state, including free memory (traversing `kmem` free list) and the number of active processes.

### [MP2: CPU Scheduling](MP2-Scheduler/)
**Goal:** Replace the default Round-Robin scheduler with a sophisticated **Multilevel Feedback Queue (MLFQ)**.
- **MLFQ Implementation:** Designed a 3-layer priority queue system:
  - **L1 (High Priority):** Preemptive Shortest Job First (SJF).
  - **L2 (Medium Priority):** Non-preemptive Priority Scheduling.
  - **L3 (Low Priority):** Round-Robin.
- **Aging Mechanism:** Implemented aging to prevent starvation, promoting processes to higher queues after extended waiting periods.
- **Custom System Calls:** Added `priorfork` to set initial process priority and logic to track CPU burst times for SJF approximation.

### [MP3: Virtual Memory & Paging](MP3-PageTables/)
**Goal:** Enhance memory management with advanced paging techniques and lazy allocation.
- **Page Table Visualization:** Implemented `vmprint()` to traverse and display the 3-level page table tree structure for debugging.
- **vDSO (Read-Only Page):** Mapped a read-only page shared between kernel and user space to accelerate `getpid()` without context switching.
- **Lazy Allocation:** Modified `sbrk()` to defer physical memory allocation. Handled page faults in `usertrap()` to allocate memory only when accessed.
- **Demand Paging & Swapping:** Implemented `madvise()` with `MADV_DONTNEED` and `MADV_WILLNEED` to manage swap space, allowing pages to be swapped out to disk and brought back on demand.

### [MP4: File System](MP4-FileSystem/)
**Goal:** Extend the xv6 file system to support larger files and symbolic links.
- **Large Files:** Extended the inode structure to support **Doubly-Indirect Blocks**, increasing the maximum file size from 268 blocks to ~66,666 blocks.
- **Symbolic Links:** Implemented `symlink(target, path)` system call.
  - Handled recursive path lookup for nested symlinks.
  - Implemented cycle detection to prevent infinite loops during path resolution.
  - Added flags (`O_NOFOLLOW`) to control link traversal.
- **Directory Symlinks:** Extended support to allow `cd` into symbolic links pointing to directories.

### [Pthreads: Producer-Consumer Problem](Pthreads/)
**Goal:** Solve a complex synchronization problem using POSIX Threads.
- **Dynamic Thread Scaling:** Implemented a **Consumer Controller** that dynamically scales the number of consumer threads based on the workload (queue size thresholds).
- **Thread-Safe Queue:** Designed a generic `TSQueue` using Mutex locks and Condition Variables to handle concurrent access safely.
- **Architecture:** Managed a pipeline of Reader → Input Queue → Producers → Worker Queue → Consumers → Output Queue → Writer.

---

## How to Run (xv6 Projects)
Since environment consistency is critical, these projects are designed to run using **Docker**.

### 1. Running xv6 Projects (MP1 - MP4)
The xv6 projects run on QEMU within a Docker container that includes the RISC-V toolchain.

**Step 1: Pull the Docker Image**
```bash
# For amd64 architecture (Intel/AMD)
docker pull dasbd72/xv6:amd64

# For arm64 architecture (Apple Silicon/M1/M2)
docker pull dasbd72/xv6:arm64v8
```
**Step 2: Start the Container**
```bash
# Enter the project directory
cd MP1-SystemCalls

# Run Docker (Linux/macOS)
# Note: This mounts your current directory to /xv6 inside the container
docker run -it --rm -v $(pwd):/xv6 -v /xv6/mkfs -v $(pwd)/mkfs/mkfs.c:/xv6/mkfs/mkfs.c -w /xv6 --platform linux/amd64 dasbd72/xv6:amd64

# Note: If you are on Apple Silicon (M1/M2/M3), change "--platform linux/amd64" to "--platform linux/arm64/v8" 
# and the image tag to "dasbd72/xv6:arm64v8"
```
**Step 3: Build and Run xv6**
```bash
make qemu
# To exit xv6, press Ctrl+a then x
```

### 2. Running the Pthreads Project (Pthreads)
The Pthreads project uses a different environment (GCC for C++) configured via docker-compose.

**Step 1: Pull the Docker Image**
```bash
cd Pthreads
```
**Step 2: Run with Docker Compose**
```bash
# Run a specific test case (e.g., Test 00)
docker-compose run --rm build ./main 200 tests/00.in output.txt
# Verify the output
docker-compose run --rm build python3 scripts/verify.py --output output.txt --answer tests/00.ans
# Run the auto-grading script
docker-compose run --rm build ./grade-pthread-public
```

## Disclaimer
These codes are for educational and archival purposes. If you are currently taking this course, please adhere to the academic integrity policy and do not copy this code.
