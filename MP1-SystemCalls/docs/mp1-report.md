# MP1 Report

## Trace Code Analysis

### System Call Execution Flow
以 `read` 系統呼叫為例，詳細追蹤執行流程：

#### 前情提要

* **ecall**: 是一個 instruction 能將 PC 轉換到 kernel-defined entry point。當 ecall 被呼叫之後，會進入 kernel，並進入 uservec、usertrap 和 syscall 執行。

* **stvec**: kernel 將 trap handler 的 address 寫在這，RISC-V 會跳到這處理 trap。

* **Trampoline**
    * 在 handbook chapter2 中提到，xv6 利用 **trampoline page 和 trapframe page 在 kernel 和 user space** 之間做轉換。
    * 一個特別的 page，裡面放 uservec（xv6 的 trap handler entrance；stvec 指向它）。
    * 映射位置：在 **每個行程的使用者頁表與核心頁表中，都映射到同一個虛擬位址 TRAMPOLINE**。
    * xv6 中，因為發生 trap 不會切換 page，所以 page table 中需要有一個 **mapping 可以 map 到 stvec，也就是 trampoline 內的 uservec**。
    * 且 trap handling code 要在 kernel 中執行，所以 kernel page table 也需要有 stvec 的 mapping。
    * 簡而言之，user virtual address space 與 kernel address space 中的 trapframe 區塊都映射到同一個實體位置使 user -> kernel 與 kernel -> user 方便切換
    
![graph](./process_virtual_address.png)
#### 1. User Space: `user/grep.c/read()`
```c
// grep中呼叫 read 函數
read(fd, buffer, size);
```
#### 2. System Call Stub: `user/usys.S/read`
```assembly
.global read
read:
    li a7, SYS_read  # 將 read 的系統呼叫編號載入 a7
    ecall            # 執行系統呼叫，CPU 從 user mode -> supervisor mode
    ret
```

#### 3. Trap Entry: `kernel/trampoline.S/uservec`
```assembly
.globl uservec
uservec: 
    ...
    
    # 將 a0 存入 sscratch 這個通用暫存器
    csrw sscratch, a0 
    
    # 將 a0 設為Trapframe ，上面有說到，user 和kernel的trapframe address 是一樣的
    li a0, TRAPFRAME 
    
    # 將 user register 保存在 Trapframe ，位置是夠的（kernel/proc.h
    sd ... ）
    
    # initialize kernel stack pointer, from p->trapframe->kernel_sp
    ld sp, 8(a0)

    # make tp hold the current hartid, from p->trapframe->kernel_hartid
    ld tp, 32(a0)

    # load the address of usertrap(), from p->trapframe->kernel_trap
    ld t0, 16(a0)
    
    # fetch the kernel page table address, from p->trapframe->kernel_satp.
    ld t1, 0(a0)

    # wait for any previous memory operations to complete, so that
    # they use the user page table.
    sfence.vma zero, zero

    # install the kernel page table.
    csrw satp, t1

    # flush now-stale user entries from the TLB.
    sfence.vma zero, zero

    # # 跳轉到 usertrap(), which does not return
    jr t0
    
userret:
    # 復原 user register
```
* Trapframe 幫助 process 保存其當前的狀態並在執行完系統呼叫後恢復 
* 因為32 個一般暫存器都還是使用者程式的值，不能直接亂用，所以 uservec 先用 sscratch 暫存 a0 來取得一個可用暫存器，接著把 32 個使用者暫存器寫進映射在 TRAPFRAME 的 trapframe。在使用者頁表下能寫入它；切到核心頁表後，核心再透過 p->trapframe 的實體位址繼續使用同一份資料。
#### 4. Trap Handler: `kernel/trap.c/usertrap()`
```c
void
usertrap(void)
{
  int which_dev = 0;

  if((r_sstatus() & SSTATUS_SPP) != 0)
    panic("usertrap: not from user mode");

  // send interrupts and exceptions to kerneltrap(),
  // since we're now in the kernel.
  w_stvec((uint64)kernelvec);// 因為如果在kernel mode 又發生其他中斷，需要轉交kerneltrap()處理

  struct proc *p = myproc();// 獲取當前 process
  
    
    // 將user program 的PC存起來，不存的話kernel yeild給
    // 其他kernel process threas 執行，毀跑到其他user program
  p->trapframe->epc = r_sepc(); 
  if(r_scause() == 8){ // 來自ecall
    // system call

    if(killed(p))
      exit(-1);

    // sepc points to the ecall instruction,
    // but we want to return to the next instruction.
    p->trapframe->epc += 4;// 若來自系統呼叫則將 epc 指向 ecall 的下一個指令及 ret

    // an interrupt will change sepc, scause, and sstatus,
    // so enable only now that we're done with those registers.
    intr_on();

    syscall();// 呼叫系統呼叫處理函數
      
  } else if((which_dev = devintr()) != 0){ // device 的interrupt
    // ok
  } else {
    printf("usertrap(): unexpected scause %p pid=%d\n", r_scause(), p->pid);
    printf("            sepc=%p stval=%p\n", r_sepc(), r_stval());
    setkilled(p);
  }

  if(killed(p))
    exit(-1);

  // give up the CPU if this is a timer interrupt.
  if(which_dev == 2)
    yield();

  usertrapret(); // 執行完後返回 user space
}
```
流程：
1. 交由kernelvec 而非uservec 
2. 將user program 的PC存起來
3. 若來自系統呼叫則將 epc 指向 ecall 的下一個指令及 ret
4. 呼叫系統呼叫處理函數
5. if time out -> give up CPU
6. 執行完後返回 user space

#### 5. System Call Dispatcher: `kernel/syscall.c/syscall()`
```c
void 
syscall(void) 
{
    int num = p->trapframe->a7;  // 取得系統呼叫號碼
    p->trapframe->a0 = syscalls[num]();  // 呼叫對應函數及 sys_read 並將返回值存到a0
}
```

#### 6. System Call Implementation: `kernel/sysfile.c/sys_read()`
```c
uint64 
sys_read(void) 
{
    // 從 trapframe 取得參數
    argaddr(1, &p);
    argint(2, &n);
    if(argfd(0, 0, &f) < 0)
        return -1;
    return fileread(f, addr, n); // 執行實際讀取操作
}
```
#### 7. follow-up implementation
1. fileread() 根據檔案類型呼叫對應的讀取函數
2. 後續利用 copyout() 將數據從 kernel 複製到 user buffer
3. 最後返回 read() 得到實際讀取的字數

## Implementation Details

### 1. Trace System Call Implementation

#### Modified Files and Changes:

**Makefile**
```makefile
UPROGS=\
    $U/_trace\
    
```

**user/user.h**
```c
int trace(int);
```

**user/usys.pl**
```perl
entry("trace");
```

**kernel/syscall.h**
```c
#define SYS_trace  22
```

**kernel/proc.h** - 在 proc 中新增：
```c
struct proc {
    int trace_mask;          
};
```

**kernel/sysproc.c** - 新增 sys_trace 函數：
```c
uint64
sys_trace(void)
{
    int mask;
    argint(0, &mask);
    myproc()->trace_mask = mask;
    return 0;
}
```
- argint(0, &mask) 將 p->trapframe->a0 賦予 mask
- 接者將當前 process 的 trace_mask 賦值

**kernel/proc.c** - 修改 fork 函數：
```c
int
fork(void)
{
    np->trace_mask = p->trace_mask;
}
```
- parent process 的 trace_mask 賦予 child process 使其也可被追蹤

**kernel/syscall.c** - 修改 syscall 函數和新增系統呼叫名稱表：
```c
static char *syscall_names[] = {
  [SYS_fork]    "fork",
  [SYS_exit]    "exit",
  [SYS_wait]    "wait",
  [SYS_pipe]    "pipe",
  [SYS_read]    "read",
  [SYS_kill]    "kill",
  [SYS_exec]    "exec",
  [SYS_fstat]   "fstat",
  [SYS_chdir]   "chdir",
  [SYS_dup]     "dup",
  [SYS_getpid]  "getpid",
  [SYS_sbrk]    "sbrk",
  [SYS_sleep]   "sleep",
  [SYS_uptime]  "uptime",
  [SYS_open]    "open",
  [SYS_write]   "write",
  [SYS_mknod]   "mknod",
  [SYS_unlink]  "unlink",
  [SYS_link]    "link",
  [SYS_mkdir]   "mkdir",
  [SYS_close]   "close",
  [SYS_trace]   "trace",
  [SYS_sysinfo] "sysinfo",
};
```
```c
void
syscall(void)
{
    int num;
    struct proc *p = myproc();

    num = p->trapframe->a7;
    if(num > 0 && num < NELEM(syscalls) && syscalls[num]) {
        p->trapframe->a0 = syscalls[num]();
        
        // 檢查是否需要追蹤此系統呼叫
        if(p->trace_mask & (1 << num)) {
            printf("%d: syscall %s -> %d\n", 
                   p->pid, syscall_names[num], p->trapframe->a0);
        }
    } else {
        printf("%d %s: unknown sys call %d\n",
                p->pid, p->name, num);
        p->trapframe->a0 = -1;
    }
}
```

### 2. Sysinfo System Call Implementation

#### Modified Files and Changes:

**Makefile**
```makefile
UPROGS=\
    $U/_sysinfotest\
```
**user/user.h** - 新增函數宣告
```c
struct sysinfo;
int sysinfo(struct sysinfo*);
```

**kernel/sysproc.c** - 新增 sys_sysinfo 函數：
```c
uint64
sys_sysinfo(void)
{
  uint64 addr;
  struct sysinfo info;
  struct proc *p = myproc();
  argaddr(0, &addr);
  info.freemem = kfreemem();
  info.nproc = nproc();

  if(copyout(p->pagetable, addr, (char *)&info, sizeof(info)) < 0)
    return -1;
  return 0;
}
```
- copyout(pagetable, 目標位置, 來源位置, 資料長度) 目的是將 kernel space 的 資料複製到 user space 

**kernel/kalloc.c** - 新增可用記憶體統計函數：
```c
uint64
kfreemem(void)
{
  struct run *r;
  uint64 free_mem = 0;

  acquire(&kmem.lock);
  r = kmem.freelist;
  while(r){
    free_mem += PGSIZE;
    r = r->next;
  }
  release(&kmem.lock);

  return free_mem;
}
```
- 利用 run 去統計 kmem 有多少 free page 


**kernel/proc.c** - 新增使用中進程統計函數：
```c
uint64
nproc(void)
{
  uint64 proc_count = 0;
  for(struct proc *p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    if(p->state != UNUSED)
        proc_count++;
    release(&p->lock);
  }
  return proc_count;
}
```
- NPROC 為最多同時存在 process 數

**kernel/defs.h** - 新增函數宣告：
```c
uint64          kfreemem(void);
uint64          nproc(void);
```




