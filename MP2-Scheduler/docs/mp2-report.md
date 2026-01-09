# MP2 Report

## Trace Code Analysis
### 前言 :

#### 問題 :
- 由於 timer interrupt 可能在任何時刻發生，不論當下是在執行 user or kernel code，並且就算是 kernel 也無法在重要的操作禁止 timer interrupt
- 因此若讓 timer interrupt handler (`kernel/kernelvec.S/timervec:`) 直接進行複雜的操作可能會干擾 kernel 的運行，造成不穩定
#### 解法 : - 採用兩階段處理
1. Machine Mode :
    - timer interrupt handler 做最少的操作
    - 透過請求 RISC-V 處理器產生一個 software interrupt
    - 接著立即返回
2. Supervisor Mode :
    - RISC-V 用一般的 trap 機制來傳遞 software interrupt 給 kernel
    - 而 kernel 可以 **禁止** software interrupt
    - 使 kernel 可安全的處理重要的操作
    - 具體的處理程式在 `kernel/trap.c/devintr()`

#### 1.1 Machine Mode : `kernel/start.c/timerinit()` - 初始化 timer interrupt
```c
void
timerinit()
{

  int id = r_mhartid(); // 獲取 hart id 

  int interval = 10000; 
  *(uint64*)CLINT_MTIMECMP(id) = *(uint64*)CLINT_MTIME + interval; // 設定此 hart 下次中斷的時間點 

  // prepare information in scratch[] for timervec.
  // scratch[0..2] : space for timervec to save registers.
  // scratch[3] : address of CLINT MTIMECMP register.
  // scratch[4] : desired interval (in cycles) between timer interrupts.
  uint64 *scratch = &timer_scratch[id][0];
  scratch[3] = CLINT_MTIMECMP(id);
  scratch[4] = interval;
  w_mscratch((uint64)scratch);

  // set the machine-mode trap handler.
  w_mtvec((uint64)timervec);

  // enable machine-mode interrupts.
  w_mstatus(r_mstatus() | MSTATUS_MIE);

  // enable machine-mode timer interrupts.
  w_mie(r_mie() | MIE_MTIE);
}
```
- CLINT_MTIME 系統標準時間存放的位置 
- mscratch 暫存器存 scratch 這個指向當前 hart 的中斷處理一維陣列

#### 1.2 Timer Interrupt Handler : `kernel/kernelvec.S/timervec:` - 當 mtimw >= mtimecmp (觸發 timer interrupt)
```assembly
timervec:
        # start.c has set up the memory that mscratch points to:
        # scratch[0,8,16] : register save area.
        # scratch[24] : address of CLINT's MTIMECMP register.
        # scratch[32] : desired interval between interrupts.
        
        csrrw a0, mscratch, a0                  # swap a0 跟 mscratch(scratch array address) 
        sd a1, 0(a0)                            # scratch[0] = a1
        sd a2, 8(a0)                            # scratch[1] = a2
        sd a3, 16(a0)                           # scratch[2] = a3

        # schedule the next timer interrupt
        # by adding interval to mtimecmp.
        ld a1, 24(a0) # CLINT_MTIMECMP(hart)    
        ld a2, 32(a0) # interval
        ld a3, 0(a1)
        add a3, a3, a2
        sd a3, 0(a1)                           # 將下一次 timer interrupt 的時間點再存進 CLINT_MTIMECMP(hart)

        # arrange for a supervisor software interrupt
        # after this handler returns.
        li a1, 2
        csrw sip, a1

        # 恢復原狀
        ld a3, 16(a0)                           
        ld a2, 8(a0)
        ld a1, 0(a0)
        csrrw a0, mscratch, a0

        mret                                 
```
- `timerinit()` 將 CLINT_MTIMECMP(id) 與 interval 存在 scratch[3], scratch[4] 並將 scratch array address 存在 mscratch 這個暫存器 
- `timervec:` 則將 a0 改去存 scratch array address 而 mscratch 存原本的 a0
  - 原本的 a1, a2, a3 也都分別保存在 scratch[0], scratch[1], scratch[2]
  - 此時 a1 就可以拿來放 scratch[3], scratch[4] 即 CLINT_MTIMECMP(id) 與 interval 並設置下一次 timer interrupt 的具體時間
- sip 為 Supervisor Interrupt Pending 的暫存器，目的是告訴 RISC-V:「有一個軟體中斷待處理」

### 前情提要 :
- 此時 RISC-V 處理器看到 sip 暫存器被設定(有軟體中斷待處理)
- 硬體自動觸發軟體中斷
  - 如果原本在 user mode : 
      - `kernel/trampoline.S:uservec` -> `usertrap` -> `devintr` -> `clockintr`
  - 如果原本在 supervisor mode : 
      - `kernel/kernelvec.S:kernelvec` -> `kerneltrap` -> `devintr` -> `clockintr`

#### 2.1 Trap Entry: `kernel/trampoline.S/uservec:`
```assembly
.globl uservec
uservec: 
    ...
    # 保存 user register to trapframe
    # set user mode to supervisor mode
    # jump to usertrap()
    ...
```
#### 2.2 Trap Handler: `kernel/trap.c/usertrap()`
```c
void
usertrap(void)
{
  int which_dev = 0;

  if((r_sstatus() & SSTATUS_SPP) != 0)
    panic("usertrap: not from user mode");

  // send interrupts and exceptions to kerneltrap(),
  // since we're now in the kernel.
  w_stvec((uint64)kernelvec);

  struct proc *p = myproc();
  
  // save user program counter.
  p->trapframe->epc = r_sepc();
  
  if(r_scause() == 8){ // 由於來源不是 system call 而是 timer interrupt 所以這個 if 內不會被執行
    ...
    ...
  } else if((which_dev = devintr()) != 0){ // 進入 devintr() <-- 走這裡
    // ok
  } else {
    ...
    ...
  }

  if(killed(p))
    exit(-1);

  // give up the CPU if this is a timer interrupt.
  if(which_dev == 2)
    implicityield();

  usertrapret();
}
```
- 由於進入 usertrap() 的原因不是來自 system call 因此另外處理

#### 2.3 Interrupt Router: `kernel/trap.c/devintr()`
```c
// check if it's an external interrupt or software interrupt,
// and handle it.
// returns 2 if timer interrupt,
// 1 if other device,
// 0 if not recognized.
int
devintr()
{
  uint64 scause = r_scause();

  if((scause & 0x8000000000000000L) &&
     (scause & 0xff) == 9){
    // this is a supervisor external interrupt, via PLIC.

    // irq indicates which device interrupted.
    int irq = plic_claim();

    if(irq == UART0_IRQ){
      uartintr();
    } else if(irq == VIRTIO0_IRQ){
      virtio_disk_intr();
    } else if(irq){
      printf("unexpected interrupt irq=%d\n", irq);
    }

    // the PLIC allows each device to raise at most one
    // interrupt at a time; tell the PLIC the device is
    // now allowed to interrupt again.
    if(irq)
      plic_complete(irq);

    return 1;
  } else if(scause == 0x8000000000000001L){
    // software interrupt from a machine-mode timer interrupt,
    // forwarded by timervec in kernelvec.S.

    if(cpuid() == 0){ // 只有 core 0 才可以去更新 ticks
      clockintr();
    }
    
    // acknowledge the software interrupt by clearing
    // the SSIP bit in sip.
    w_sip(r_sip() & ~2);

    return 2;
  } else {
    return 0;
  }
}
```
- 在 xv6 中 core 0 為第一個啟動並初始化整個系統也是唯一能去執行 `clockintr()` 的 core
- 若是其他 core 則不會進入 if 而是在清除 SSIP bit 後 return 2 並執行 `implicityield()`進行排程

#### 2.3 Interrupt Service Routine: `kernel/trap.c/clockintr()`
```c
void
clockintr()
{
  acquire(&tickslock);
  ticks++;
  wakeup(&ticks);
  release(&tickslock);
}
```
- ticks 記錄著 core 0 從系統啟動到當前總共經歷了幾次 timer interrupt
  - 將其乘上 interval 即可得到系統運行時間

#### 3.1 Trap Entry: `kernel/kernelvec.S/kernelvec:`
```assembly
kernelvec:
        # make room to save registers.
        addi sp, sp, -256

        # save the registers.
        ...
        ...
        # call the C trap handler in trap.c
        call kerneltrap

        # restore registers.
        ...
        ...
        addi sp, sp, 256

        # return to whatever we were doing in the kernel.
        sret
```
- kernel trap 保持核心暫存器，並跳轉到`kerneltrap()`

#### 3.2 Trap Handler: `kernel/trap.c/kerneltrap()`
```c
// interrupts and exceptions from kernel code go here via kernelvec,
// on whatever the current kernel stack is.
void 
kerneltrap()
{
  int which_dev = 0;
  // 保存重要的暫存器
  uint64 sepc = r_sepc();        
  uint64 sstatus = r_sstatus();  
  uint64 scause = r_scause();    
  
  // 檢查從哪一個 mode 來的
  if((sstatus & SSTATUS_SPP) == 0)
    panic("kerneltrap: not from supervisor mode");
  // kernel 處理 trap 時 interrupts 應該是關閉的
  if(intr_get() != 0) 
    panic("kerneltrap: interrupts enabled");

  // 檢查中斷類型
  if((which_dev = devintr()) == 0){ 
    printf("scause %p\n", scause);
    printf("sepc=%p stval=%p\n", r_sepc(), r_stval());
    panic("kerneltrap");
  }

  // give up the CPU if this is a timer interrupt.
  if(which_dev == 2 && myproc() != 0 && myproc()->state == RUNNING)
    implicityield();

  // the yield() may have caused some traps to occur,
  // so restore trap registers for use by kernelvec.S's sepc instruction.
  w_sepc(sepc);
  w_sstatus(sstatus);
}
```
- 在 `kerneltrap()` 中除了檢查 which_dev 如同 `usertrap()` 額外檢查了 myproc() != 0 與 state 是否為 running 這是因為當 timer interrupt 發生在 S-mode 時不一定有對應的 user process, 也不一定有 process 在 running 情況較 U-mode 複雜因此需做額外檢查

### Trace state transition function
#### 1. New -> Ready 路徑 :
- 路徑1 : `userinit` -> `allocproc` -> `pushreadylist` 
  - 創建系統第一個 process
  - 因此無 parent ， 為系統所有 process 的祖先
- 路徑2 : `fork` or `priorfork` -> `allocproc` -> `pushreadylist`
  - 透過正在系統運行的 process 創建一個子 process

#### 1.1 New -> Ready: `kernel/proc.c/userinit()` - the first process
```c
// Set up first user process.
void
userinit(void)
{
  struct proc *p;

  p = allocproc();
  initproc = p;
  
  // allocate one user page and copy initcode's instructions
  // and data into it.
  uvmfirst(p->pagetable, initcode, sizeof(initcode));
  p->sz = PGSIZE;

  // prepare for the very first "return" from kernel to user.
  p->trapframe->epc = 0;      // user program counter
  p->trapframe->sp = PGSIZE;  // user stack pointer

  safestrcpy(p->name, "initcode", sizeof(p->name)); // process name "initcode"
  p->cwd = namei("/"); // 設置 process 當前目錄為根目錄

  p->state = RUNNABLE;
  procstatelog(p);
  pushreadylist(p); // push 進 ready queue

  release(&p->lock);
}
``` 
- `allocproc()`找到一塊 UNUSED 的 PCB 並分配給該 process 
  - 當中呼叫的`proc_pagetable(p)`會創建該 process 的 pagetable
  - 但其只負責如 trampoline 與 trapframe 的映射 userspace 仍是空的
- `uvmfirst()`則是來處理 userspace 的虛擬映射

#### 1.1.2 New -> Ready: `kernel/proc.c/priorfork() && fork()` 
```c
// Fork but with a priority level for scheduling.
int
priorfork(int priority, int statelogenabled)
{
  int i, pid;
  struct proc *np;  // new_process
  struct proc *p = myproc();

  // Allocate process.
  if((np = allocproc()) == 0){
    return -1;
  }

  np->priority = priority;               // fork 將 np -> priority = 149
  np->statelogenabled = statelogenabled; // np -> statelogenabled = 0

  // Copy user memory from parent to child.
  if(uvmcopy(p->pagetable, np->pagetable, p->sz) < 0){
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  np->sz = p->sz;

  // copy saved user registers.
  *(np->trapframe) = *(p->trapframe);

  // Cause fork to return 0 in the child.
  np->trapframe->a0 = 0;

  // increment reference counts on open file descriptors.
  for(i = 0; i < NOFILE; i++)
    if(p->ofile[i])
      np->ofile[i] = filedup(p->ofile[i]);
  np->cwd = idup(p->cwd);

  safestrcpy(np->name, p->name, sizeof(p->name));

  pid = np->pid;

  release(&np->lock);

  acquire(&wait_lock);
  np->parent = p;
  release(&wait_lock);

  acquire(&np->lock);
  procstatelog(np); // Initial state log
  np->state = RUNNABLE;
  procstatelog(np);
  pushreadylist(np);
  release(&np->lock);

  return pid;
}
```

#### 1.2 New -> Ready: `kernel/proc.c/allocproc()` 
```c
// Look in the process table for an UNUSED proc.
// If found, initialize state required to run in the kernel,
// and return with p->lock held.
// If there are no free procs, or a memory allocation fails, return 0.
static struct proc*
allocproc(void)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state == UNUSED) {
      goto found;
    } else {
      release(&p->lock);
    }
  }
  return 0;

found:
  p->pid = allocpid();
  p->state = USED;

  // Allocate a trapframe page.
  if((p->trapframe = (struct trapframe *)kalloc()) == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // An empty user page table.
  p->pagetable = proc_pagetable(p);
  if(p->pagetable == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // Set up new context to start executing at forkret,
  // which returns to user space.
  memset(&p->context, 0, sizeof(p->context));
  p->context.ra = (uint64)forkret;
  p->context.sp = p->kstack + PGSIZE;

  return p;
}
```

#### 1.3 New -> Ready: `kernel/proc.c/pushreadylist()` 
```c
// scheduler managed, push to ready list
void
pushreadylist(struct proc *p)
{
  struct proclistnode *pn;
  if((pn = allocproclistnode(p)) == 0) {
    panic("pushreadylist: allocproclistnode");
  }
  pushbackproclist(&readylist, pn);
}
```
- `allocproclistnode()`分配一個 proclistnode 的節點給 pn
- 並透過`pushbackproclist()`放進 readylist 的尾端

#### 2. Running -> Ready 路徑 : `kerneltrap`, `usertrap` -> `yield` -> `pushreadylist` -> `sched` -> `kernel/switch.S:swtch`
- 當在運行中的 process 發生 timer interrupt 或是被 higher priority process preemptive 則會從 Running state -> Ready state

#### 2.1 Running -> Ready: `kernel/trap.c/kerneltrap()`與`kernel/trap.c/usertrap()`
- 前面有提到當 running process 遇到 interrupt 時會依據當前的 mode (user or kernel) 去做對應的處理，如當前在 kernel mode 就會觸發 kerneltrap() 反之則觸發 usertrap()，並在當中做一些檢查與狀態保存。
- 若是因為 timer interrupt 觸發則不論是哪一個 mode 都會去執行 `implicityield()` 進而執行 `yield()`

#### 2.2 Running -> Ready: `kernel/proc.c/yield()`
```c
// Give up the CPU for one scheduling round.
void
yield(void)
{
  struct proc *p = myproc();
  acquire(&p->lock);
  p->state = RUNNABLE; // 原本 running 的 process 改成 runnable
  procstatelog(p);     
  pushreadylist(p);    // 並重新放回 readyqueue 
  sched();
  release(&p->lock);
}
```

#### 2.3 Running -> Ready: `kernel/proc.c/pushreadylist()`
```c
// scheduler managed, push to ready list
void
pushreadylist(struct proc *p)
{
  struct proclistnode *pn;
  if((pn = allocproclistnode(p)) == 0) { // 為此 process 配置一節點 pn
    panic("pushreadylist: allocproclistnode");
  }
  pushbackproclist(&readylist, pn);      // 而後 push 到 ready queue
}
```
- 在 xv6 的設計中，每個 process 在 ready queue 下的資料結構是用一個節點表示，不同的節點連結前後節點，形成一個雙向鏈結串列。

#### 2.4 Running -> Ready: `kernel/proc.c/sched()`
```c
// Switch to scheduler.  Must hold only p->lock
// and have changed proc->state. Saves and restores
// intena because intena is a property of this
// kernel thread, not this CPU. It should
// be proc->intena and proc->noff, but that would
// break in the few places where a lock is held but
// there's no process.
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

  if(!holding(&p->lock))      // 確保目前 process 的鎖已經被持有避免
    panic("sched p->lock");
  if(mycpu()->noff != 1)      // 只能持有一個鎖 避免 race condition
    panic("sched locks");
  if(p->state == RUNNING)     // p->state 應該是 RUNNABLE 
    panic("sched running");
  if(intr_get())              // interrupt 要關閉，因為這是一個 atomic operation
    panic("sched interruptible");

  intena = mycpu()->intena;   // save
  swtch(&p->context, &mycpu()->context);
  mycpu()->intena = intena;   // restore
}
```
- intena 為 interrupt enable 的縮寫，但由於不同 process 再不同狀態的不一樣，所以需要CPU保存以防止復寫
#### 2.5 Running -> Ready: `kernel/Swtch.S/swtch:`
```assembly
# Context switch
#
#   void swtch(struct context *old, struct context *new);
# 
# Save current registers in old. Load from new.	

.globl swtch
swtch:
        sd ra, 0(a0)
        sd sp, 8(a0)    
        ...               
        ...
        sd s11, 104(a0)

        ld ra, 0(a1)
        ld sp, 8(a1)
        ...
        ...
        ld s11, 104(a1)
        
        ret
```

#### 3. Running -> Waiting 路徑 : `sys_sleep` -> `sleep` -> `sched`
- 當 running process 需要等待一某個事件，利用 sleep system call 使得此期間可釋放 CPU 給予其他 process 使用

#### 3.1 Running -> Waiting: `kernel/sysproc.c/sys_sleep()`
```c
uint64
sys_sleep(void)
{
  int n;        // 用來記錄要 sleep 多久
  uint ticks0;  // 開始 sleep 時的時間

  argint(0, &n);
  if(n < 0)
    n = 0;
  acquire(&tickslock);
  ticks0 = ticks;
  while(ticks - ticks0 < n){
    if(killed(myproc())){ // 檢查要 sleep 前是否已經被 kill 了
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}
```
- 為何用 while 而非 if ， 當 process A, B 都在 sleep 但 A sleep(10), B sleep(100) after 10 ticks wakeup() 會將 A, B 都叫醒，但 B 還沒睡飽，因此需要再度檢查 ticks - ticks0 < n ， 使其能繼續睡

#### 3.2 Running -> Waiting: `kernel/proc.c/sleep()` 
```c
// Atomically release lock and sleep on chan.
// Reacquires lock when awakened.
void
sleep(void *chan, struct spinlock *lk)
{
  struct proc *p = myproc();
  struct channel *cn;
  struct proclistnode *pn;
  
  // Must acquire p->lock in order to
  // change p->state and then call sched.
  // Once we hold p->lock, we can be
  // guaranteed that we won't miss any wakeup
  // (wakeup locks p->lock),
  // so it's okay to release lk.
  // mp2: also need to acquire channel lock

  acquire(&p->lock);  //DOC: sleeplock1
  if((cn = findchannel(chan)) == 0 && (cn = allocchannel(chan)) == 0) {
    panic("sleep: allocchannel");
  }
  release(lk);

  // Go to sleep.
  p->chan = chan;
  p->state = SLEEPING;
  procstatelog(p);

  if((pn = allocproclistnode(p)) == 0) {
    panic("sleep: allocproclistnode");
  }
  pushbackproclist(&cn->pl, pn);
  release(&cn->lock);

  sched();

  // Tidy up.
  p->chan = 0;

  // Reacquire original lock.
  release(&p->lock);
  acquire(lk);
}
```
- 由於從 `sys_sleep()` 進到 `sleep()` 時拿了 tickslock 這個鎖(因為要對ticks操作)，但 `sleep()` 的操作需要對 process 的狀態進行調整，因此需要拿 p->lock，為了避免 race condition，在拿到 p->lock 後應該釋放 tickslock，並在釋放完 p->lock 後再取回

#### 3.3 Running -> Waiting: `kernel/proc.c/sched()`
- 前面介紹過 sched() 函式所做的安全檢查，並 call swtch 
- 而 swtch 做的事正是保存這個call sleep() process (ex: process A) 的 register，並 load 進 scheduler() 的 register 使的 CPU 的 program counter 切換到 schedular() 函式中 `swtch(&c->context, &p->context);` 的下一行並繼續進行排程工作

#### 4. Waiting -> Ready 路徑 : `clockintr` -> `wakeup`
- 每次系統發生 timer interrupt 時 cpu 0 去更新 ticks 
- 並 call wakeup(&ticks) 將在 ticks 上的 process 移入 readyqueue

#### 4.2 Waiting -> Ready: `kernel/proc.c/wakeup()`
```c
// Wake up all processes sleeping on chan.
// Must be called without any p->lock.
void
wakeup(void *chan)
{
  struct proc *p;
  struct channel *cn;
  struct proclistnode *pn;

  if((cn = findchannel(chan)) == 0) {
    // channel not initialized
    return;
  }
  while((pn = popfrontproclist(&cn->pl)) != 0){ // 清空該 channel 上的 proclist
    p = pn->p;
    freeproclistnode(pn);
    acquire(&p->lock);
    // Assertions
    if(p == myproc()) {
      panic("wakeup: wakeup self");
    }
    if(p->state != SLEEPING) {
      panic("wakeup: not sleeping");
    }
    if(p->chan != chan) {
      panic("wakeup: wrong channel");
    }
    p->state = RUNNABLE;
    procstatelog(p);
    pushreadylist(p); //並 push 進 ready queue
    release(&p->lock);
  }
  // free channel since it is empty
  cn->used = 0;
  release(&cn->lock);
}
```
- 在xv6中，行程需要 waiting 的原因有非常多種因此傳入參數採用void *chan 去對接收所傳進來的指標

#### 5. Running -> Terminated 路徑 : `sys_exit` -> `exit` -> `sched`
- running process 透過呼叫 exit() 後續由系統接管執行對應的 system call `sys_exit()`
#### 5.1 Running -> Terminated: `kernel/sysproc.c/sys_exit()`
```c
uint64
sys_exit(void)
{
  int n;
  argint(0, &n); 
  exit(n);   
  return 0;  // not reached
}
```
- exit(n) 並不會 return (process 終止) 但 sys_exit() 被宣告為 uint64 因此需要 return 0
#### 5.2 Running -> Terminated: `kernel/proc.c/exit()`
```c
// Exit the current process.  Does not return.
// An exited process remains in the zombie state
// until its parent calls wait().
void
exit(int status)
{
  struct proc *p = myproc();

  if(p == initproc)   // initproc 是所有 process 的始祖若終止則將面臨系統崩壞
    panic("init exiting");

  // Close all open files.
  for(int fd = 0; fd < NOFILE; fd++){
    if(p->ofile[fd]){
      struct file *f = p->ofile[fd];
      fileclose(f);
      p->ofile[fd] = 0;
    }
  }

  begin_op();
  iput(p->cwd);
  end_op();
  p->cwd = 0;

  acquire(&wait_lock);

  // Give any children to init.
  reparent(p);

  // Parent might be sleeping in wait().
  wakeup(p->parent);
  
  acquire(&p->lock);

  p->xstate = status;
  p->state = ZOMBIE;
  procstatelog(p);

  release(&wait_lock);

  // Jump into the scheduler, never to return.
  sched();
  panic("zombie exit");
}
```
- `reparent(p)`會將當前要終止的 process 的 child 其 parent 指標指向 initproc
-  process exit 後重新交由 schedular 重新排程

#### 6. Ready -> Running 路徑 : `scheduler` -> `kernel/switch.S:swtch` -> `popreadylist` -> `kernel/switch.S:swtch`
- 當 CPU 目前無 process 在 running(前一個 process `yield()`，`sleep()`or`exit()`)，則 `scheduler`會從 readyqueue 中選擇一個 process 進到 running

#### 6.1 Ready -> Running: `kernel/proc.c/scheduler()`
```c
// Per-CPU process scheduler.
// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.  It loops, doing:
//  - choose a process to run.
//  - swtch to start running that process.
//  - eventually that process transfers control
//    via swtch back to the scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();
  
  c->proc = 0;
  for(;;){
    // Avoid deadlock by ensuring that devices can interrupt.
    intr_on();

    if((p = popreadylist()) == 0) {  // 從 readyqueue 中 pop process A
      // no runnable processes, waiting...
      continue;
    }
    acquire(&p->lock);
    if(p->state != RUNNABLE) { // process A 由於是從 readyqueue 中取出所以state應為 runnable
      panic("scheduler: p->state != RUNNABLE");
    }

    // Switch to chosen process.  It is the process's job
    // to release its lock and then reacquire it
    // before jumping back to us.
    p->startrunningticks = ticks;
    p->state = RUNNING;
    c->proc = p;
    procstatelog(p);
    swtch(&c->context, &p->context);

    // Process is done running for now.
    // It should have changed its p->state before coming back.
    c->proc = 0;

    release(&p->lock);
  }
}
```
#### 6.2 Ready -> Running: `kernel/Swtch.S/swtch:`
- 由於 CPU 即將開始執行這個進入 running state 的 process 因此需要先將當前 register 的內容保存，並載入這個 process 上次 running 狀態的 register

## Implementation
![graph](./state_graph.png)
### 初始設置
In proc.h，我們在process中加入一些針對process的設定，其中ticks結尾為當下跑到的時間點(timestamp)；time結尾命名為對於時間的累計。
```c
struct proc
{
  //...
  int startrunningticks;       // ticks when the process started running
  int totaltime ;              // total time the process has run
  int remainbursttime;               // process burst time
  int estimatedbursttime;          // estimated burst time
  int enteredreadylistticks;    // ticks when the process entered the ready list
  int level;                 // process level for mlfq
  //...
}
```
In proc.c：
* L1 L2 分別是sortedproclist
* L3是readylistL3
* cmp_bursttime是用於L1在插入readylist時，利用此function插於正確位置上
* cmp_priority同cmp_bursttime用途，而其適用於L2比較prioity時用。
並在proclistinit中，對每個ready queue進行初始化。
```c
struct sortedproclist readylist[2]; // 0: high, 1: medium, 2: low
struct proclist readylistL3 ; // low priority level uses RR time quantum = 10
int cmp_bursttime(struct proc *a, struct proc *b) ;
int cmp_priority(struct proc *a, struct proc *b) ;
//...
void
proclistinit(void)
{
  initsortedproclist(&readylist[0] , cmp_bursttime ); // L1
  initsortedproclist(&readylist[1] , cmp_priority ); // L2
  initproclist(&readylistL3); // L3
}
//...
int cmp_priority (struct proc *p1, struct proc *p2) {
  // higher priority first
  if (p1->priority < p2->priority) return -1; 
  if (p1->priority > p2->priority) return 1;
  // if same priority, lower pid first
  if (p1->pid < p2->pid) return 1;
  if (p1->pid > p2->pid) return -1;
  return 0;
}
int cmp_bursttime (struct proc *p1, struct proc *p2) {
  // shorter burst time first
  if (p1->remainbursttime > p2->remainbursttime ) return -1; // break 
  if (p1->remainbursttime < p2->remainbursttime) return 1;
  // if same burst time, lower pid first
  if (p1->pid < p2->pid) return 1;
  if (p1->pid > p2->pid) return -1;
  return 0; 
}
    
```
### A New->Ready
對 estimatebursttime 和 remainbursttime 進行初始化
```c
static struct proc*
allocproc(void)
{
  //...
  p->estimatedbursttime = 0 ;
  p->remainbursttime = p->estimatedbursttime; // reset burst time when pushed to ready list
  p->totaltime = 0;
}
```
### B Ready->Running
開始計時
```c
void
scheduler(void)
{
  //...
  p->startrunningticks = ticks;
  //...
}
```
### C Running->Ready
在implicityield中，因為在每個time interrupt都會進來，因此先做aging（後面有提到aging實作），之後對於每個process自己的level進行檢查：
* L1需要檢查L1 head process的reaminbursttime（根據estimatedburstitme 檢查還有多少time可以跑）和當前process比較，如果readylist中較小則preempt
* L2只需要檢查是否有process在L1中（因為L2是non preemptive）
* L3 則是需要在quantumn 10 用完之後放入 readylist 最後（FIFO）
* 如果preempt，則需要進行yield()
* 在yeild()中，因為是將process從running放回ready，所以需要將執行時間（totaltime）進行加總，並減掉remainbursttime。
```c
// Aging
void
yield(void)
{
  struct proc *p = myproc();
  acquire(&p->lock);
  p->state = RUNNABLE;
  p->totaltime += ticks - p->startrunningticks;
  p->remainbursttime-= ticks - p->startrunningticks;
  // p->enteredreadylistticks = ticks;
  procstatelog(p);
  pushreadylist(p);
  sched();
  release(&p->lock);
}
// Implicit yield is called on timer interrupt
void
implicityield(void)
{
  struct proc *p = myproc();
  aging();
  switch (p->level) {
    case 1:
      
      if(sizesortedproclist(&readylist[0]) > 0)
      {
        acquire(&readylist[0].lock);
        int temp = (readylist[0].head)->next->p->remainbursttime; //new process's burst time
        release(&readylist[0].lock);
        if(temp < p->remainbursttime) {
          yield();
        }
      }
      break;
    case 2:
      if(sizesortedproclist(&readylist[0]) > 0)
      yield();
    // no preemption for priority scheduling
      break;
    case 3:
      if(sizesortedproclist(&readylist[0]) > 0 || sizesortedproclist(&readylist[1]) > 0)
      yield();

      if(ticks - p->startrunningticks >= 10) {
        // time quantum = 10
        yield();
      }
      break;
    default:
  }
}
```
### D Running->Waiting
先對此輪執行時間加總後，針對estimatedbursttime進行估計（$t_i = \lfloor(T + t_{i-1}) / 2\rfloor$），並將執行時間歸零，以進行下一輪計時。
```c
void
sleep(void *chan, struct spinlock *lk)
{
  //...
  p->totaltime += ticks - p->startrunningticks;
  if(p->level ==1)
  {
  p->estimatedbursttime = (p->estimatedbursttime + p->totaltime) / 2;
  }
  p->totaltime = 0;
  //...
}
```
### E
起床後，將remainbursttime設為estimatedbursttime。
```c
void
wakeup(void *chan)
{
  //...
  p->remainbursttime = p->estimatedbursttime; 
  //...
}
```

### Aging
這邊因為有three level 的ready queue，我們有在sturct proc中加入enteredreadylistticks 紀錄process進入readylist 的時間戳記，以用於檢查是否在readylist等待超過三十秒：
* L1 : 因為L1是psjf，所以不針對其進行aging。
* L2 : traverse L2 ，如果等待時長超過20秒其priority便+1，且若priority >= 100便將其塞入L1
* L3 : 同L2（依L3規則）
```c
// Aging
void
aging(void)
{
  for(struct proclistnode *pn = readylist[1].head->next; pn != readylist[1].tail; pn = pn->next)
  {
    struct proc *p = pn->p;
    acquire(&p->lock);
    if(ticks - p->enteredreadylistticks < 20) {
      release(&p->lock);
      continue;
    }
    // aging
    p->priority += 1 ;
    p->enteredreadylistticks = ticks; 
    pn = pn->prev; // because pn will be removed from the list below
    // move to level 1
    if (p->priority >= 100)
    {
      // promote to level 1
      p->level = 1;
      release(&p->lock);
      struct proclistnode *temp = popsortedproclist(&readylist[1]);
      pushsortedproclist(&readylist[0], temp );
      continue;
    } 
    else
    {
      release(&p->lock);
      break;
    }
  }
  for( struct proclistnode *pn = readylistL3.head->next; pn != readylistL3.tail; pn = pn->next)
  {

    struct proc *p = pn->p;
    acquire(&p->lock);
    if(ticks - p->enteredreadylistticks < 20) {
      release(&p->lock);
      continue;
    }
    struct proclistnode *temp = pn ; pn = pn->prev; // because pn will be removed from the list below
    p->priority += 1 ;
    p->enteredreadylistticks = ticks;

    // move to level 3
    if (p->priority < 50)
    {
      release(&p->lock);
      continue;
    } 
    p->level = 2;
    release(&p->lock);

    removeproclist(&readylistL3, temp);
    pushsortedproclist(&readylist[1], temp);

  }
}

```
### pushreadylist & popreadylist
* pushreadylist : 先紀錄進入readylist之時間戳記，在依priority分類，在真正插入readylist時，L1及L2會依照remainbursttime及priority進行排序插入。
* popreadylist：依順序L1~L3檢查有無process進行提取。
```c
// scheduler managed, push to ready list
void
pushreadylist(struct proc *p)
{
  struct proclistnode *pn;
  p->enteredreadylistticks = ticks;
  if((pn = allocproclistnode(p)) == 0) {
    panic("pushreadylist: allocproclistnode");
  }
  //pushbackproclist(&readylist, pn);
  //p->totaltime = 0;
  if (p->priority >= 100 && p->priority < 150 )
  {
    p->level = 1;
    pushsortedproclist(&readylist[0], pn);
  }
  else if(p->priority >= 50 && p->priority < 100)
  {
    p->level = 2;
    pushsortedproclist(&readylist[1], pn);
  }
  else if(p->priority >= 0 && p->priority < 50)
  {
    p->level = 3;
    pushbackproclist(&readylistL3, pn);
  }
  else
  {
    panic("pushreadylist: invalid priority");
  }

}

// scheduler managed, pop from ready list
struct proc*
popreadylist()
{
  struct proc *p;
  struct proclistnode *pn;
  /*if((pn = popfrontproclist(&readylist)) == 0) {
    return 0; // no runnable processes
  }*/
  if ((pn = popsortedproclist(&readylist[0])) == 0) 
  { // L1
    if ((pn = popsortedproclist(&readylist[1])) == 0) 
    { // L2
      if ((pn = popfrontproclist(&readylistL3)) == 0) 
      { // L3
        return 0; // no runnable processes
      }
    }
  }
  p = pn->p;
  freeproclistnode(pn);
  return p;
}

```






