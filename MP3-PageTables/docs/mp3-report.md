# MP3 Report
  
## Trace Code Analysis

#### 1.1 kernel/main.c/main()
> 此程式碼為 kernel 第一個被執行的 C 語言函數，其主要任務為硬體的初始化
與設定記憶體管理，最後建立第一個 User process ，最後啟動 Schedular 讓系統開始運作

使用volatile，cpuid() == 0 進行kvm init，其他等cpuid() = 0 結束。最後才開始scheduler()
```C
// volatile 告訴 compiler 這個變數可能會被多個 thread 隨時修改，因此不要 cache 在 register 每次都要去 memory 讀取
volatile static int started = 0; 


// start() jumps here in supervisor mode on all CPUs.
void
main()
{
  if(cpuid() == 0){ // CPU 0 
    consoleinit();
    printfinit();
    printf("\n");
    printf("xv6 kernel is booting\n");
    printf("\n");
    // allocate 一個 128*1024*1024 的空間
    kinit();         // physical page allocator 
    // 初始化kernel virtual memory ，包括UART, VIRTIO, PLIC, TRAMPOLINE etc ...
    kvminit();       // create kernel page table
    kvminithart();   // turn on paging
    procinit();      // process table
    trapinit();      // trap vectors
    trapinithart();  // install kernel trap vector
    plicinit();      // set up interrupt controller
    plicinithart();  // ask PLIC for device interrupts
    binit();         // buffer cache
    iinit();         // inode table
    fileinit();      // file table
    virtio_disk_init(); // emulated hard disk
    userinit();      // first user process
    __sync_synchronize();
    started = 1;
  } else {  // other CPU
    while(started == 0)
      ;
    __sync_synchronize();
    printf("hart %d starting\n", cpuid());
    kvminithart();    // turn on paging
    trapinithart();   // install kernel trap vector
    plicinithart();   // ask PLIC for device interrupts
  }

  // 當init結束後，開始scheduling
  scheduler();        
}

```

#### 1.2 kernel/proc.c/scheduler()
```c
void scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();

  c->proc = 0;
  for (;;)
  {
    // Avoid deadlock by ensuring that devices can interrupt.
    intr_on();

    for (p = proc; p < &proc[NPROC]; p++)
    {
      acquire(&p->lock);
      if (p->state == RUNNABLE)
      {
        // Switch to chosen process.  It is the process's job
        // to release its lock and then reacquire it
        // before jumping back to us.
        p->state = RUNNING;
        c->proc = p;
        swtch(&c->context, &p->context);

        // Process is done running for now.
        // It should have changed its p->state before coming back.
        c->proc = 0;
      }
      release(&p->lock);
    }
  }
}
```

#### 1.3 kernel/switch.S
> 由於 CPU 即將開始執行這個進入 running state 的 process 因此需要先將當前 register 的內容保存，並載入這個 process 上次 running 狀態的 register
```assembly
# Context switch
.globl swtch
swtch:
      # store old process register
      # load new process register
      ret
```

#### 1.4 kernel/proc.c/forkret()
> 建立行程時 `allocproc()` 
```C
p->context.ra = (uint64)forkret;  // <- 將返回地址設為 forkret
```
> 因此當 `swtch` 載入 ra 到 register 最後執行 ret 就會跳轉到 `forkret()`  
> 而之所以 `fsinit()` 不能在 `main()` 執行就是因為 main 是在初始化系統，並沒有任何 user process ，而 fsinit 會去讀 disk 呼叫 `sleep()` 等 I/O ， 因此才將 fsinit 移到這裡來實作  
```C
// A fork child's very first scheduling by scheduler()
// will swtch to forkret. 
void forkret(void)
{
  static int first = 1;

  // Still holding p->lock from scheduler.
  release(&myproc()->lock);

  // 檔案系統初始化（fsinit(ROOTDEV)）被schdule 在第一個一般行程的核心脈絡中執行（forkret() 第一次回來時），而不是在 main() 裡，因為初始化過程可能會呼叫會「睡眠（sleep）」的路徑；而sleep()/sched() 只允許在「有目前行程（myproc()）的核心執行緒」情況下使用，因為shced()中是利用 swtch(&p->context, &mycpu()->context)在process和cpu之間切換，然後切回schduler()。
  if (first)
  {
    // File system initialization must be run in the context of a
    // regular process (e.g., because it calls sleep), and thus cannot
    // be run from main().
    first = 0;
    fsinit(ROOTDEV);
  }

  usertrapret();
}
```

#### 1.5 kernel/trap.c/usertrapret()
> 從 kernel mode 到 user mode 的最後一個 function
目的是在跳回 user space 前，把硬體狀態設定好，並打包好下次重回 kernel space 的參數

1.關閉interrupt直到回來user space
```C
//
// return to user space
//
void usertrapret(void)
{
  struct proc *p = myproc();

  // we're about to switch the destination of traps from
  // kerneltrap() to usertrap(), so turn off interrupts until
  // we're back in user space, where usertrap() is correct.
  intr_off();  // 關閉interrupt直到回user space

```
2.將syscalls, interrupts, exceptions傳給uservec，確保之後在user trap時跳到正確的地方
```C
  // send syscalls, interrupts, and exceptions to uservec in trampoline.S
  uint64 trampoline_uservec = TRAMPOLINE + (uservec - trampoline);
  w_stvec(trampoline_uservec);

```
3.設定一些當process進入kernel時，需要的trapframe value。
```C
  // set up trapframe values that uservec will need when
  // the process next traps into the kernel.
  p->trapframe->kernel_satp = r_satp();         // kernel page table
  p->trapframe->kernel_sp = p->kstack + PGSIZE; // process's kernel stack
  p->trapframe->kernel_trap = (uint64)usertrap;
  p->trapframe->kernel_hartid = r_tp(); // hartid for cpuid()

  // set up the registers that trampoline.S's sret will use
  // to get to user space.
```
4.設定mode，準備好要切回使用者分頁表的 satp 值。satp 是「Supervisor Address Translation and Protection」暫存器，持有目前page root。稍後在 trampoline 的 userret 裡會真正寫入 satp。
```C
  // set S Previous Privilege mode to User.
  unsigned long x = r_sstatus();
  x &= ~SSTATUS_SPP; // clear SPP to 0 for user mode
  x |= SSTATUS_SPIE; // enable interrupts in user mode
  w_sstatus(x);

  // set S Exception Program Counter to the saved user pc.
  w_sepc(p->trapframe->epc);

  // tell trampoline.S the user page table to switch to.
  uint64 satp = MAKE_SATP(p->pagetable);
```
計算userret 作為要jump的地方，並跳過去執行
```C
  // jump to userret in trampoline.S at the top of memory, which
  // switches to the user page table, restores user registers,
  // and switches to user mode with sret.
  uint64 trampoline_userret = TRAMPOLINE + (userret - trampoline);
  ((void (*)(uint64))trampoline_userret)(satp);
}
```
#### 1.6 kernel/trampoline.S/userret
> 在 `usertrapret()` 我們還在使用 kernel page table，但 user program 必須在 user page table 下執行。
因此我們必須透過 trapoline 這個跳板來將 `satp` 寫入。

將 a0 暫存器的內容，寫入到 satp CSR，現在 satp 指向到 user space process 的 page table，接著從 TRAPFRAME 回復暫存器的值 (TRAPFRAME 存放 user space 的暫存器資訊)。也稱為 context switch 中的恢復 context。
sret從kernel切換至user。
```
.globl userret
userret:
        # userret(pagetable)
        # called by usertrapret() in trap.c to
        # switch from kernel to user.
        # a0: user page table, for satp.

        # switch to the user page table.
        sfence.vma zero, zero
        csrw satp, a0
        # 刷新 TLB 確保 CPU 不會用到舊的 page
        sfence.vma zero, zero

        li a0, TRAPFRAME

        # restore all but a0 from TRAPFRAME
        ld ra, 40(a0)
        #.....
    
    # restore user a0
        ld a0, 112(a0)
        
        # return to user mode and user pc.
        # usertrapret() set up sstatus and sepc.
        sret
```
#### 1.7 kernel/exec.c/exec()
幫某個 ELF 可載入的程式段（program header）把檔案內容一頁一頁讀進來：對每一頁用 walkaddr() 找到目標實體位址，然後用 readi() 從 inode 讀資料填入。這正是handbook血的uvmalloc 先配記憶體，再由 loadseg 逐頁寫入。
```C
static int
loadseg(pagetable_t pagetable, uint64 va, struct inode *ip, uint offset, uint sz)
{
  uint i, n;
  uint64 pa;

  for(i = 0; i < sz; i += PGSIZE){
    pa = walkaddr(pagetable, va + i);
    if(pa == 0)
      panic("loadseg: address should exist");
    if(sz - i < PGSIZE)
      n = sz - i;
    else
      n = PGSIZE;
    if(readi(ip, 0, (uint64)pa, offset+i, n) != n)
      return -1;
  }
  
  return 0;
}
```
> 
exec function 入口
```C
int
exec(char *path, char **argv)
{
  char *s, *last;
  int i, off;
  uint64 argc, sz = 0, sp, ustack[MAXARG], stackbase;
  struct elfhdr elf;
  struct inode *ip;
  struct proghdr ph;
  pagetable_t pagetable = 0, oldpagetable;
  struct proc *p = myproc();

  begin_op();

  if((ip = namei(path)) == 0){
    end_op();
    return -1;
  }
  ilock(ip);
```
1. 檢查ELF header
```C
  // Check ELF header
  if(readi(ip, 0, (uint64)&elf, 0, sizeof(elf)) != sizeof(elf))
    goto bad;
  // ELF_MAGIC 標記是否是一個可執行檔
  if(elf.magic != ELF_MAGIC)
    goto bad;
  // create new page table
  // 萬一 exec 過程失敗，可以安全返回原程式繼續執行，因此到最後一刻都不會動舊的 page table
  if((pagetable = proc_pagetable(p)) == 0)
    goto bad;
```
將 program load 至memory。
uvmalloc allocate 新的 user page 給 program，load segmentation 利用 readi() load 進 memory 
```C
  // Load program into memory.
  for(i=0, off=elf.phoff; i<elf.phnum; i++, off+=sizeof(ph)){
    if(readi(ip, 0, (uint64)&ph, off, sizeof(ph)) != sizeof(ph))
      goto bad;
    if(ph.type != ELF_PROG_LOAD)
      continue;
    if(ph.memsz < ph.filesz)
      goto bad;
    if(ph.vaddr + ph.memsz < ph.vaddr)
      goto bad;
    if(ph.vaddr % PGSIZE != 0)
      goto bad;
    uint64 sz1;
    if((sz1 = uvmalloc(pagetable, sz, ph.vaddr + ph.memsz, flags2perm(ph.flags))) == 0)
      goto bad;
    sz = sz1;
    if(loadseg(pagetable, ph.vaddr, ip, ph.off, ph.filesz) < 0)
      goto bad;
  }
  iunlockput(ip);
  end_op();
  ip = 0;

  p = myproc();
  uint64 oldsz = p->sz;
```
allocate 兩個 page 給他，一個是 guard page，一個是放資料的。
guard page 的用途是用來防止 Stack Overflow 如果一直遞迴呼叫函數導致 stack pointer 超過一個 page 會撞到此 guard page 而觸發page fault，並 kill process
```C
  // Allocate two pages at the next page boundary.
  // Make the first inaccessible as a stack guard.
  // Use the second as the user stack.
  sz = PGROUNDUP(sz);
  uint64 sz1;
  if((sz1 = uvmalloc(pagetable, sz, sz + 2*PGSIZE, PTE_W)) == 0)
    goto bad;
  sz = sz1;
  uvmclear(pagetable, sz-2*PGSIZE);
  sp = sz; // sp為size大小
  stackbase = sp - PGSIZE; // 之後會用減的去check內容是什麼，一個一個減
```
將argv放置ustack，把剛才在組好的 ustack[]（裡面放的是各字串在 user space 的位址）整排複製到 user stack；此時 sp 就是 argv 陣列的使用者位址。
```C
  // Push argument strings, prepare rest of stack in ustack.
  for(argc = 0; argv[argc]; argc++) {
    if(argc >= MAXARG)
      goto bad;
    sp -= strlen(argv[argc]) + 1; // 將sp減掉argv的長度
    sp -= sp % 16; // riscv sp must be 16-byte aligned 16 bit對齊
    if(sp < stackbase)
      goto bad;
    if(copyout(pagetable, sp, argv[argc], strlen(argv[argc]) + 1)  < 0)//從kernel copyout到user
      goto bad;
    ustack[argc] = sp;
  }
  ustack[argc] = 0;

  // push the array of argv[] pointers.
  sp -= (argc+1) * sizeof(uint64); // 利用sp(stack pointer)將argc push
  sp -= sp % 16;
  if(sp < stackbase)
    goto bad;
  if(copyout(pagetable, sp, (char *)ustack, (argc+1)*sizeof(uint64)) < 0)
    goto bad;

```
將sp （ustack 的address）放入 p->trapframe->a1 
```C
  // arguments to user main(argc, argv)
  // argc is returned via the system call return
  // value, which goes in a0.
  p->trapframe->a1 = sp; // a1 是argv

  // Save program name for debugging.
  for(last=s=path; *s; s++)
    if(*s == '/')
      last = s+1;
  safestrcpy(p->name, last, sizeof(p->name));
    
```
設定暫存器讓新程式能拿到參數：p->trapframe->a1 = sp（a1=argv），而 exec() 的回傳值 argc 會進 a0（系統呼叫回傳值），所以 main(argc, argv) 能被正確呼叫。
```C
  // Commit to the user image.
  oldpagetable = p->pagetable;
  p->pagetable = pagetable;
  p->sz = sz;
  p->trapframe->epc = elf.entry;  // initial program counter = main
  p->trapframe->sp = sp; // initial stack pointer
  proc_freepagetable(oldpagetable, oldsz);

  return argc; // this ends up in a0, the first argument to main(argc, argv)

 bad:
  if(pagetable)
    proc_freepagetable(pagetable, sz);
  if(ip){
    iunlockput(ip);
    end_op();
  }
  return -1;
}

```

### 2 process’s virtual address space?
#### 2.1 user/user.h/sbrk() -> user/usys.pl -> kernel/sysproc.c/sys_sbrk()
和之前HW1一樣，syscall 基本操作和寫法。
```C
uint64
sys_sbrk(void)
{
  uint64 addr;
  int n;

  argint(0, &n);
  addr = myproc()->sz;
  if (growproc(n) < 0)
    return -1;
  return addr;
}
```
#### 2.4 kernel/proc.c/growproc()
如果大於就uvamalloc page給他，小於就deallloc。
```C
  if (n > 0)
  {
    if ((sz = uvmalloc(p->pagetable, sz, sz + n, PTE_W)) == 0)
    {
      return -1;
    }
  }
  else if (n < 0)
  {
    sz = uvmdealloc(p->pagetable, sz, sz + n);
  }
```
#### 2.5 kernel/vm.c/uvmalloc()
```C
// Allocate PTEs and physical memory to grow process from oldsz to
// newsz, which need not be page aligned.  Returns new size or 0 on error.
uint64
uvmalloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz, int xperm)
{
  char *mem;
  uint64 a;

  if (newsz < oldsz)
    return oldsz; // trivial

  oldsz = PGROUNDUP(oldsz); // 要和PAGE大小對齊
  for (a = oldsz; a < newsz; a += PGSIZE)
  {
    mem = kalloc();// 向核心的物理頁配置器要page大小記憶體。
    if (mem == 0)
    {
      uvmdealloc(pagetable, a, oldsz);把之前已經映射好的新頁釋放
      return 0;
    }
    memset(mem, 0, PGSIZE);
    if (mappages(pagetable, a, PGSIZE, (uint64)mem, PTE_R | PTE_U | xperm) != 0)    
    // 將這一頁物理位址 mem 映射到使用者頁表的虛擬位址 a。
    // 權限：PTE_R、PTE_U
    {
      kfree(mem);
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
  }
  return newsz;// 全部配置並映射成功，回傳新的大小
}
```

## Implementation
### 1. Print Page Table
> ![image](./addr_translation.png)

> xv6 採用 Sv39 的定址模式，及 register 雖有 64-bit 但用於 virtual address 的只有低位元的那 39-bit，而其又被切分為4部分，包括 L2 page ， L1 page ， L0 page 皆 9-bit 剩下 12-bit 則為 page offset
#### 1.1 寫 vmprint() function: `kernel/vm.c/vmprint()` && `kernel/vm.c/flagprint()`
```c
/* Print those flage bit*/
/* Call by vmprrint*/
void flagprint(pte_t pte)
{
  if (pte & PTE_S) printf(" blockno=%p", (pte >> 10));
  if (pte & PTE_V) printf(" V");
  if (pte & PTE_R) printf(" R");
  if (pte & PTE_W) printf(" W");
  if (pte & PTE_X) printf(" X");
  if (pte & PTE_U) printf(" U");
  if (pte & PTE_S) printf(" S");
  printf("\n");
}

/* Print multi layer page table. */
void vmprint(pagetable_t pagetable)
{
  /* mp3 TODO */
  printf("page table %p\n", pagetable);
  pagetable_t ptb2 = pagetable;
  pte_t pte;
  for (int i = 0; i < 512; i++)
  {
    pte = ptb2[i];
    if (!(pte & PTE_V)) continue;
    printf("  %d: pte=%p va=%p pa=%p", i, pte, (uint64)i << 30, PTE2PA(pte));
    flagprint(pte);
    pagetable_t ptb1 = (pagetable_t)PTE2PA(pte);
    for(int j = 0; j < 512; j++)
    {
      pte = ptb1[j];
      if (!(pte & PTE_V)) continue;
      printf("    %d: pte=%p va=%p pa=%p", j, pte, ((uint64)i << 30) + ((uint64)j << 21), PTE2PA(pte));
      flagprint(pte);
      pagetable_t ptb0 = (pagetable_t)PTE2PA(pte);
      for(int k = 0; k < 512; k++)
      {
        pte = ptb0[k];
        if (!(pte & PTE_V) && !(pte & PTE_S)) continue;
        printf("      %d: pte=%p va=%p pa=%p", k, pte, ((uint64)i << 30) + ((uint64)j << 21) + ((uint64)k << 12), PTE2PA(pte));
        flagprint(pte);
      }
    }
  }
}
```

### 2. Add a read only share page

#### 2.1 在proc.h中增加 usersyscall 的page
```C
  #ifdef LAB_PGTBL
  struct usyscall *usyscall; // User syscall data page
  #endif
```
#### 2.2 在allocproc() 中 allocate 一個page給他
```C
  // Allocate a syscall data page.
  #ifdef LAB_PGTBL
  if ((p->usyscall = (struct usyscall *)kalloc()) == 0) 
  {
    freeproc(p);
    release(&p->lock);
    return 0;
  }
  p->usyscall->pid = p->pid;
  #endif
```
#### 2.3 在kfree()中，free 掉allocate 的page
> 釋放 RAM
```C
  #ifdef LAB_PGTBL
  if (p->usyscall)
    kfree((void *)p->usyscall);
  p->usyscall = 0;
  #endif
```
#### 2.4 在procpagetable()中，把USYSCALL的page map 到 virtual address
```C  
#ifdef LAB_PGTBL
  if (mappages(pagetable, USYSCALL, PGSIZE,
               (uint64)(p->usyscall), PTE_R | PTE_U ) < 0)
  {
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmunmap(pagetable, TRAPFRAME, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }
#endif
```
#### 2.5 proc_freepagetable() ，該unmap的unmap掉
> 釋放 pagetable
```C
void proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  #ifdef LAB_PGTBL
  uvmunmap(pagetable, USYSCALL, 1, 0);
  #endif
  uvmfree(pagetable, sz);
}
```
### 3. Generate a Page Fault

#### 3.1 修改 srbk 系統處理: `kernel/sysproc.c/sys_sbrk()`
```c
uint64
sys_sbrk(void)
{
  uint64 addr;
  int n;

  argint(0, &n);
  addr = myproc()->sz;
  if (n > 0) 
  {
    myproc()->sz += n;
  }
  else if (n < 0)
  {
    // 當不需那麼多 space 時要 dealloc virtual memory
    myproc()->sz = uvmdealloc(myproc()->pagetable, myproc()->sz, myproc()->sz + n);
  }
  // 因為要 lazy allocate 等 pagefault 時才處理
  // if (growproc(n) < 0) <- 註解
  //   return -1;
  return addr;
}
``` 

#### 3.2 新增 page fault 處理: `kernel/trap.c/usertrap()`
```c
void usertrap(void)
{
  ...   
  // page fault 發生時需要 handle_pgfault()
  else if (r_scause() == 13 || r_scause() == 15)
  {
    if (handle_pgfault() != 0)
    {
      setkilled(p);
    }
  }
  ...
}
```
#### 3.3 新增 page fault handler: `kernel/paging.c/handle_pgfault()`
```c
/* Page fault handler */
int handle_pgfault()
{
  /* Find the address that caused the fault */
  uint64 va = r_stval(); 

  /* mp3 TODO */
  struct proc *p = myproc();
  char *mem;
  // if the address is nonlegal
  if (va >= p->sz) 
  {
    return -1;
  }
  // alloc physical memory for the page
  if ((mem = kalloc()) == 0) 
  {
    return -1;
  }
  memset(mem, 0, PGSIZE);
  // create PTE and map it to PA
  if (mappages(p->pagetable, PGROUNDDOWN(va), PGSIZE, (uint64)mem, PTE_U | PTE_R | PTE_W | PTE_X) != 0) 
  {
    kfree(mem);
    return -1;
  }
  return 0;

}
```
#### 3.4 修改 page mapping function: `kernel/vm.c/uvmunmap()`
- 在 lazy allocation 中由於 process 可能認為其有某些 page
- 但實際上在其 page table 裡根本就沒有對應的 mapping
- 因此需要跳過一些對未分配 pte 的 panic
```c
void uvmunmap(pagetable_t pagetable, uint64 va, uint64 npages, int do_free)
{
  uint64 a;
  pte_t *pte;

  if ((va % PGSIZE) != 0)
    panic("uvmunmap: not aligned");

  for (a = va; a < va + npages * PGSIZE; a += PGSIZE)
  {
    // 當 pte 本身就不存在
    if ((pte = walk(pagetable, a, 0)) == 0) 
      // panic("uvmunmap: walk"); <- 註解
      continue;
    // pte 存在但 valid bit 為 0
    if ((*pte & PTE_V) == 0)
      // panic("uvmunmap: not mapped"); <- 註解
      continue;
    if (PTE_FLAGS(*pte) == PTE_V)
      panic("uvmunmap: not a leaf");
    if (do_free)
    {
      uint64 pa = PTE2PA(*pte);
      kfree((void *)pa);
    }
    *pte = 0;
  }
}
```
### 4. Demand Paging and Swapping
#### 4.1 新增 memory advise 的 system call 實作
```c
/* Map pages to physical memory or swap space. */
int madvise(uint64 base, uint64 len, int advice)
{
  /* mp3 TODO */
  struct proc *p = myproc();
  uint64 va_start = PGROUNDDOWN(base);
  uint64 va_end = PGROUNDUP(base + len);
  // check illegal
  if (base + len > p->sz)
  {
    return -1;
  }
  switch (advice)
  {
    // NORMAL 跳過
    case MADV_NORMAL:
      break;
    // 將來需要 access alloc
    case MADV_WILLNEED:
      for (uint64 a = va_start; a < va_end; a += PGSIZE)
      {
        // 找到 VA 對應的 PTE
        pte_t *pte = walk(p->pagetable, a, 0);
        // 檢查 lazy alloc 
        if (pte == 0 || (*pte & PTE_V) == 0) 
        {
          char *mem = kalloc();
          if (mem == 0)
          {
            return -1;
          }
          memset(mem, 0, PGSIZE);
          // 建立所需的 pagetable 與 PTE 並將其 map 到剛 alloc 的 mem space  
          if (mappages(p->pagetable, a, PGSIZE, (uint64)mem, PTE_U | PTE_R | PTE_W | PTE_X) != 0)
          {
            kfree(mem);
            return -1;
          }
        }
        // 被 swap 到 swap space 了
        else if (*pte & PTE_S) 
        {
          uint blockno = (*pte) >> 10; 
          uint64 flags = PTE_FLAGS(*pte);

          char *mem = kalloc();
          if (mem == 0) return -1;

          // 從 swap space 抓資料
          begin_op();
          read_page_from_disk(ROOTDEV, mem, blockno);
          bfree_page(ROOTDEV, blockno); 
          end_op();

          // 更新 pte (ex: 將 S bit 移除 並更新 PTE_V
          *pte = PA2PTE((uint64)mem) | (flags & ~PTE_S) | PTE_V;
          
        }
      }
      break;
    // 將來不需再 access
    case MADV_DONTNEED:
      for (uint64 a = va_start; a < va_end; a += PGSIZE)
      {
        pte_t *pte = walk(p->pagetable, a, 0);
        // lazy alloc 可直接跳過
        if (pte == 0 || (*pte & PTE_V) == 0)
        {
          continue;
        }
        // 有映射的話要
        // 1. 將其 swap 到 swap space
        // 2. 將對應的 mem space free
        // 3. 依照 spec 設對應的 flag bits
        if (*pte & PTE_V) 
        {
          uint64 pa = PTE2PA(*pte);

          begin_op();
          uint blockno = balloc_page(ROOTDEV);
          write_page_to_disk(ROOTDEV, (char*)pa, blockno);
          end_op();

          kfree((void*)pa);

          uint64 flags = PTE_FLAGS(*pte);
          flags &= ~PTE_V;
          flags |= PTE_S;
          *pte = PA2PTE(pa) | flags;
        }
      }
      break;
    default:
      return -1;
  }
  return 0;
}
```
#### 4.2 修改 vmprint 
```c
/* Print those flage bit*/
/* Call by vmprrint*/
void flagprint(pte_t pte)
{
  if (pte & PTE_S) printf(" blockno=%p", (pte >> 10)); // <- print blockno
  if (pte & PTE_V) printf(" V");
  if (pte & PTE_R) printf(" R");
  if (pte & PTE_W) printf(" W");
  if (pte & PTE_X) printf(" X");
  if (pte & PTE_U) printf(" U");
  if (pte & PTE_S) printf(" S"); // <- print PTE_S
  printf("\n");
}

/* Print multi layer page table. */
void vmprint(pagetable_t pagetable)
{
  ...
  for (int i = 0; i < 512; i++)
  {
    ...
    // print L2 page table
    ...
    for(int j = 0; j < 512; j++)
    {
      ...
      // print L1 page table
      ...
      for(int k = 0; k < 512; k++)
      {
        ...
        if (!(pte & PTE_V) && !(pte & PTE_S)) continue; // <- when s bit is 1 then print
        // print L0 page table
        ...
      }
    }
  }
}
```
