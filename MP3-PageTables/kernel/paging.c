#include "param.h"
#include "types.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "defs.h"
#include "proc.h"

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
