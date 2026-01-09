# MP4 Report

## Trace Code Analysis
![image](./xv6%20file%20system.png)
> 這張圖片展示 xv6 檔案系統在 disk 上的 logical layout
### Part A: Writing to a Large File
#### A.1 kernel/sysfile.c/sys_write()
> 將 user 傳入的 fd (open file table 的檔案索引)轉換成 kernel struct file 指標
```c
uint64
sys_write(void)
{
  struct file *f;
  int n;
  uint64 p;
  
  // 取得 user buffer addr, 要寫入的 size n, fd 對應的 struct file pointer
  argaddr(1, &p);
  argint(2, &n);
  if(argfd(0, 0, &f) < 0)
    return -1;

  return filewrite(f, p, n);
}
```
#### A.2 kernel/file.c/filewrite()
> 將檔案寫入 disk 中的 log bock 與 data block
```c
int
filewrite(struct file *f, uint64 addr, int n)
{
  int r, ret = 0;

  if(f->writable == 0)
    return -1;

  if(f->type == FD_PIPE){
    ret = pipewrite(f->pipe, addr, n);
  } else if(f->type == FD_DEVICE){
    if(f->major < 0 || f->major >= NDEV || !devsw[f->major].write)
      return -1;
    ret = devsw[f->major].write(1, addr, n);
  } else if(f->type == FD_INODE){
    // write a few blocks at a time to avoid exceeding
    // the maximum log transaction size, including
    // i-node, indirect block, allocation blocks,
    // and 2 blocks of slop for non-aligned writes.
    // this really belongs lower down, since writei()
    // might be writing a device like the console.
    
    int max = ((MAXOPBLOCKS-1-1-2) / 2) * BSIZE;  // -1 (inode block 被修改) 
                                                  // -1 (indirect block 可能被修改)
                                                  // -2 (檔案從小->大需要一個新的 indirect block，此新 block 需要修改 bitmap block)
                                                  // /2 (worst case 情況每寫入一個 datablock 就需要額外修改 bitmap block)          
    int i = 0;
    while(i < n){
      int n1 = n - i;
      if(n1 > max)  // 寫的量超過 max 就只寫 max
        n1 = max;

      begin_op();   
      ilock(f->ip);  // lock inode
      if ((r = writei(f->ip, 1, addr + i, f->off, n1)) > 0)  // writei 寫入 n1 個 bytes 到 f->off
        f->off += r;  
      iunlock(f->ip);  // unlock inode
      end_op();  // 這裡才將 memory buffer 值寫入 log block 然後再將 log block 搬到 data block (for safety)

      if(r != n1){
        // error from writei
        break;
      }
      i += r;  
    }
    ret = (i == n ? n : -1);
  } else {
    panic("filewrite");
  }

  return ret;
}
```
#### A.3 kernel/fs.c/writei()
> 將資料從 user virtual memory 複製到 kernel buffer cache
```c
// Write data to inode.
// Caller must hold ip->lock.
// If user_src==1, then src is a user virtual address;
// otherwise, src is a kernel address.
// Returns the number of bytes successfully written.
// If the return value is less than the requested n,
// there was an error of some kind.
int
writei(struct inode *ip, int user_src, uint64 src, uint off, uint n)
{
  uint tot, m;
  struct buf *bp;

  // check the number of bytes to write is reasonable or not?
  if(off > ip->size || off + n < off)
    return -1;
  if(off + n > MAXFILE*BSIZE)
    return -1;

  // tot : 目前搬了多少 bytes
  // m : 這一輪迴圈要搬多少 bytes
  for(tot=0; tot<n; tot+=m, off+=m, src+=m){
    // ask bmap : 這個第 off 的 bytes 對應的是第幾號的 block? (若 bmap 發現還沒分配，則會自動分配)
    uint addr = bmap(ip, off/BSIZE);
    if(addr == 0)
      break;
    // cache the block from disk to memory
    bp = bread(ip->dev, addr);
    m = min(n - tot, BSIZE - off%BSIZE);
    // 處理 user page table 到 kernel page table 的轉換
    if(either_copyin(bp->data + (off % BSIZE), user_src, src, m) == -1) {
      brelse(bp);
      break;
    }
    // 告訴 log 系統此 buffer 等等 commit 時要寫入 disk log block
    log_write(bp);
    brelse(bp);
  }

  if(off > ip->size)
    ip->size = off;

  // write the i-node back to disk even if the size didn't change
  // because the loop above might have called bmap() and added a new
  // block to ip->addrs[].
  iupdate(ip);

  return tot;
}
```

#### A.4 kernel/fs.c/bmap()
> 維護 inode 的 addrs 陣列，並負責 block allocation
```c
// Inode content
//
// The content (data) associated with each inode is stored
// in blocks on the disk. The first NDIRECT block numbers
// are listed in ip->addrs[].  The next NINDIRECT blocks are
// listed in block ip->addrs[NDIRECT].

// Return the disk block address of the nth block in inode ip.
// If there is no such block, bmap allocates one.
// returns 0 if out of disk space.
static uint
bmap(struct inode *ip, uint bn)
{
  // TODO: Large Files
  // You should modify bmap(),
  // so that it can handle doubly indrect inode.
  uint addr, *a;
  struct buf *bp;

  if(bn < NDIRECT){
    if((addr = ip->addrs[bn]) == 0){
      // logical addr has no disk block mapping
      addr = balloc(ip->dev);  // balloc a new data block
      if(addr == 0)  // is full
        return 0;
      ip->addrs[bn] = addr; // mapping the balloc block
    }
    return addr;
  }
  bn -= NDIRECT;

  if(bn < NINDIRECT){
    // Load indirect block, allocating if necessary.
    if((addr = ip->addrs[NDIRECT]) == 0){
      addr = balloc(ip->dev);
      if(addr == 0)
        return 0;
      ip->addrs[NDIRECT] = addr;
    }
    // 讀取 indirect block 到 memory 中的 kernel buffer cache
    bp = bread(ip->dev, addr);
    a = (uint*)bp->data;
    if((addr = a[bn]) == 0){
      addr = balloc(ip->dev); // balloc a new data block
      if(addr){
        a[bn] = addr;
        log_write(bp); // 剛是對 kernel buffer 做操作，需要將這個 buffer 改成 Dirty，end_op() 時寫回 disk
      }
    }
    brelse(bp);
    return addr;
  }

  panic("bmap: out of range");
}
```
### Part B: Deleting a Large File
#### A.1 kernel/sysfile.c/sys_unlink()
> 拆除 file name 跟 inode 間的連結 ，並減少 inode 的連結
```c
uint64
sys_unlink(void)
{
  struct inode *ip, *dp;
  struct dirent de;
  char name[DIRSIZ], path[MAXPATH];
  uint off;
  // 取得要刪除的檔案路徑
  if(argstr(0, path, MAXPATH) < 0)
    return -1;
  // start transaction (atomic)
  begin_op();
  // 找到 parent directory 的 inode
  if((dp = nameiparent(path, name)) == 0){
    end_op();
    return -1;
  }

  ilock(dp);

  // Cannot unlink "." or "..".
  if(namecmp(name, ".") == 0 || namecmp(name, "..") == 0)
    goto bad;
  // 找到該 file 對應的 inode
  if((ip = dirlookup(dp, name, &off)) == 0)
    goto bad;
  ilock(ip);

  if(ip->nlink < 1)
    panic("unlink: nlink < 1");
  if(ip->type == T_DIR && !isdirempty(ip)){
    iunlockput(ip);
    goto bad;
  }
  // 將一段全0的資料去覆蓋該 file 所在 parent dir 的檔案資訊 
  memset(&de, 0, sizeof(de));
  if(writei(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
    panic("unlink: writei");
  if(ip->type == T_DIR){
    dp->nlink--;
    iupdate(dp);
  }
  iunlockput(dp);

  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);

  end_op();

  return 0;

bad:
  iunlockput(dp);
  end_op();
  return -1;
}
```
#### A.2 kernel/fs.c/iunlockput()/iput()
> 在 `sys_unlink()` 中我們將檔案的名字從其父目錄中刪掉，並減少 nlink 後呼叫 `iunlockput()`
交給 `iput()` 去審視是否應該刪除該檔案的資料
```c
// Common idiom: unlock, then put.
void
iunlockput(struct inode *ip)
{
  iunlock(ip);
  iput(ip);
}
```
> `iput()`管理 inode 的 ref count，與檔案是否需要刪除
```c
// Drop a reference to an in-memory inode.
// If that was the last reference, the inode table entry can
// be recycled.
// If that was the last reference and the inode has no links
// to it, free the inode (and its content) on disk.
// All calls to iput() must be inside a transaction in
// case it has to free the inode.
void
iput(struct inode *ip)
{
  acquire(&itable.lock);
  // 已經沒有其他檔案 link 過去了
  if(ip->ref == 1 && ip->valid && ip->nlink == 0){
    // inode has no links and no other references: truncate and free.

    // ip->ref == 1 means no other process can have ip locked,
    // so this acquiresleep() won't block (or deadlock).
    acquiresleep(&ip->lock);

    release(&itable.lock);
    
    itrunc(ip);  // 釋放這個檔案佔用的所有 data blocks 
    ip->type = 0;  
    iupdate(ip);
    ip->valid = 0;

    releasesleep(&ip->lock);

    acquire(&itable.lock);
  }

  ip->ref--;
  release(&itable.lock);
}
```

#### A.3 kernel/fs.c/itrunc()
```c
// Truncate inode (discard contents).
// Caller must hold ip->lock.
void
itrunc(struct inode *ip)
{
  int i, j;
  struct buf *bp;
  uint *a;

  // 遍歷 inode 裡的 direct blocks
  for(i = 0; i < NDIRECT; i++){
    if(ip->addrs[i]){
      bfree(ip->dev, ip->addrs[i]);
      ip->addrs[i] = 0;
    }
  }

  // check inode's indirect blocks
  if(ip->addrs[NDIRECT]){
    // read the indirect blocks to memory
    bp = bread(ip->dev, ip->addrs[NDIRECT]);
    a = (uint*)bp->data;
    // free the data block which indirect block point to
    for(j = 0; j < NINDIRECT; j++){
      if(a[j])
        bfree(ip->dev, a[j]);
    }
    brelse(bp);
    bfree(ip->dev, ip->addrs[NDIRECT]);
    ip->addrs[NDIRECT] = 0;
  }

  ip->size = 0;
  iupdate(ip);
}
```
## Question
#### Q1 : What is the current maximum file size xv6 can support? How many numbers of direct and indirect blocks are there?
> - 12 個 direct data blocks 每個 1024 Bytes -> 共 12 KB 
> - 1 個 single indirect block，而一個 block 可以存 256 個 data block 的 pointer (1024 / 4) -> 共 256 KB
> - 總容量 : 256 + 12 = 268 KB
#### Q2 : How many blocks increase when replacing a direct block with a doubly-indirect block?
> doubly-indirect block -> 共 256 * 256 blocks = 65536 blocks
> increase blocks = 65536 - 1 (loss 1 direct block) = 65535 blocks
#### Q3 : The `bmap` and `itrunc` functions make use of the buffer cache via `bread`, `brelse`, and `log_write`. Explain the above function. 
> - `bread` (block read) 將 disk 上的 block 讀入 memory 上的 buffer cache，並拿取 buffer 鎖
> - `brelse` (buffer release) 將在 bread 拿到的鎖 unlock，讓其他在排隊的 process 有機會拿取
> - `log_write` 將被修改的 buffer 標記為 dirty ，transaction 結束後要寫入對應的 disk block
#### Q4 : Explain the importance of calling `brelse` after you are done with a buffer from `bread`.
> 若在 `bread` 完後不呼叫 `brelse` 可能造成 deadlock ，假設 Proc A 拿到 call bread 並拿到該 block 的 lock
而後 Proc B 也想讀 Proc B 會進入 sleep 去等待 lock 被 release，但因為 Proc A 不會 call `brelse`，Proc B 將永遠沉睡。
#### Q5 : To ensure crash safety, xv6 uses a write-ahead log. Trace the lifecycle of a file system transaction when creating a new file. Start from a system call like sys_open() in kernel/sysfile.c that calls create(). Explain the roles of `begin_op()`, `log_write()`, and `end_op()` from `kernel/log.c`. Describe what gets written to the on-disk log and what constitutes a "commit". Finally, explain how the recovery code (`recover_from_log`) uses the log to ensure the operation is atomic after a crash. We strongly encourage you to read the logging part(8.4) in xv6 handbook to get familiar with loggin mechanism. 
> - `begin_op()` 會檢查 log 區域是否有足夠的空間來記錄這次操作，若空間不夠則會讓 process sleep
> - `log_write()` 如上所述
> - `end_op()` 系統會記錄目前有在進行 `begin_op` -> `end_op` 的 process ，並由最後一個進行 `end_op` 的 process 將之前累積的 dirty buffer 一次寫入 disk log
> - `recover_from_log()` 為開機的檢查程式，會檢查 Disk Log 是否有已 Commit 但尚未搬到 data block 的資料 (n > 0)。若有，會將這些資料再度搬到原本的 Data Block。
#### Q6 : Explain the roles of the in-memory inode functions `iget()` and `iput()`. Describe the purpose of the reference count (`ref`) in `struct inode`.
> - `ref` 記錄在 kernel memory 有多少 pointer 指向這個 `struct inode` (ex : proc A, proc B `open ("log.txt")` inode : log.txt (ref = 2), or proc C `cd log_dir`(log.txt 所在的目錄) inode : log_dir (ref = 1))
> - `iget()` 去確認該檔案是否在 memory ，若有就將 `ref++` 若沒有就在 itable 找個空位將 `ref = 1` 並標記 `valid = 0`
> - `iput()` 為當關閉或刪除檔案時，去檢查是否 ref == 1 and nlink == 0 ，並 call `itrunc()` 將檔案刪除，或單純將 `ref--`

## Implementation
### Implematation 1 : add extra doubly-indirect blocks
#### 1.1 kernel/fs.h and kernel/file.h
> 為了支援檔案可到 66666 個 data blocks 我們將兩個 direct blocks 換成 doubly-indirect blocks，此時一個檔案最大可支援到 131338 個 data blocks
```c
// TODO: bigfile
// You may need to modify these.
#define NDIRECT 10
//#define NDIRECT 12
#define NINDIRECT (BSIZE / sizeof(uint))
//#define MAXFILE (NDIRECT + NINDIRECT)
#define NDOUBLYINDIRECT (NINDIRECT * NINDIRECT)
#define MAXFILE (NDIRECT + NINDIRECT + 2*NDOUBLYINDIRECT)
```
```c
struct inode {
  uint dev;           // Device number
  uint inum;          // Inode number
  int ref;            // Reference count
  struct sleeplock lock; // protects everything below here
  int valid;          // inode has been read from disk?

  short type;         // copy of disk inode
  short major;
  short minor;
  short nlink;
  uint size;
  //0~9 direct blocks, 10 indirect block, 11~12 doubly indirect block
  uint addrs[NDIRECT+3]; // TODO: bigfile. If you modify dinode, don't forget here.
};
```
#### 1.2 kernel/fs.c/bmap()
> `writei()` 會 call `bmap()` 去找該 byte 所對應的 block 現在 inode 的 addrs 要支援更大的檔案
```c
static uint
bmap(struct inode *ip, uint bn)
{
  // TODO: Large Files
  // You should modify bmap(),
  // so that it can handle doubly indrect inode.
  uint addr, *a;
  struct buf *bp;

  // Direct blocks. using direct blocks is enough
  if(bn < NDIRECT){
    /*
    ... direct blocks implementation ...
    */
    return addr;
  }
  bn -= NDIRECT;

  // Indirect blocks. using indirect blocks is enough
  if(bn < NINDIRECT){
    // Load indirect block, allocating if necessary.
    /*
    ... indirect blocks implementation ...
    */
    return addr;
  }

  // Doubly Indirect blocks. Large files need doubly indirect blocks
  bn -= NINDIRECT;
  if(bn < NDOUBLYINDIRECT){
    // Load doubly indirect block, allocating if necessary.
    if((addr = ip->addrs[NDIRECT+1]) == 0){  // 檢查 inode 的第 12 格是否有指向特一個 block
      addr = balloc(ip->dev);  // 沒有就分配一個
      if(addr == 0)
        return 0;
      ip->addrs[NDIRECT+1] = addr; // 將新 balloc 的 block addr assign 給 inode 的 addrs[NDIRECT+1]
    }
    bp = bread(ip->dev, addr); // 將這個 L1 disk block 讀入 memory
    a = (uint*)bp->data; 
    a = (uint*)bp->data;
    uint index1 = bn / NINDIRECT; // 找到對應的 L2 block
    uint index2 = bn % NINDIRECT; // 找 L2 block 中的 data block
  
    if((addr = a[index1]) == 0){  // 檢查 L1 block 中的 index1 是否紀錄 L2 block addr
      addr = balloc(ip->dev);
      if(addr == 0){      
        brelse(bp);
        return 0;
      }
      a[index1] = addr;
      log_write(bp);
    }
    brelse(bp);
    bp = bread(ip->dev, addr);
    a = (uint*)bp->data;
    if((addr = a[index2]) == 0){  // 檢查 L2 block 中的 index2 是否紀錄 data block addr
      addr = balloc(ip->dev);
      if(addr){
        a[index2] = addr;
        log_write(bp);
      }
    }
    brelse(bp);
    return addr;
  }
  // 第二個 double indirect block 邏輯同上
  bn -= NDOUBLYINDIRECT;
  if(bn < NDOUBLYINDIRECT){
    // Load doubly indirect block, allocating if necessary.
    if((addr = ip->addrs[NDIRECT+2]) == 0){
      addr = balloc(ip->dev);
      if(addr == 0)
        return 0;
      ip->addrs[NDIRECT+2] = addr;
    }
    bp = bread(ip->dev, addr);
    a = (uint*)bp->data;
    uint index1 = bn / NINDIRECT;
    uint index2 = bn % NINDIRECT;
    // Load indirect block, allocating if necessary.
    if((addr = a[index1]) == 0){
      addr = balloc(ip->dev);
      if(addr == 0){      
        brelse(bp);
        return 0;
      }
      a[index1] = addr;
      log_write(bp);
    }
    brelse(bp);
    bp = bread(ip->dev, addr);
    a = (uint*)bp->data;
    if((addr = a[index2]) == 0){
      addr = balloc(ip->dev);
      if(addr){
        a[index2] = addr;
        log_write(bp);
      }
    }
    brelse(bp);
    return addr;
  }
  
  panic("bmap: out of range");
}
```
#### 1.3 kernel/fs.c/itrunc()
> `itrunc()` 負責釋放 inode 占用的 disk block 因支援兩個 double indirect 因此需新增刪除邏輯
```c
void
itrunc(struct inode *ip)
{
  // TODO: Large Files
  // You should modify itruc(),
  // so that it can handle doubly indrect inode.
  int i, j;
  struct buf *bp;
  uint *a;

  // Free direct blocks.

  // Free indirect blocks.
  
  struct buf *bp2;
  // Free doubly indirect blocks.
  if(ip->addrs[NDIRECT+1]){
    bp = bread(ip->dev, ip->addrs[NDIRECT+1]); // read L1 block from disk
    a = (uint*)bp->data;
    for(j = 0; j < NINDIRECT; j++){ // find the L2 block in L1 block
      if(a[j]){
        bp2 = bread(ip->dev, a[j]);
        uint *a2 = (uint*)bp2->data;
        for(int k = 0; k < NINDIRECT; k++){ // free data block point by L2 block
          if(a2[k])
            bfree(ip->dev, a2[k]); // free data block
        }
        brelse(bp2); 
        bfree(ip->dev, a[j]); // free L2 block
      }
    }
    brelse(bp);
    bfree(ip->dev, ip->addrs[NDIRECT+1]); // free L1 block
    ip->addrs[NDIRECT+1] = 0;
  }
  // same as above
  if(ip->addrs[NDIRECT+2]){
    bp = bread(ip->dev, ip->addrs[NDIRECT+2]);
    a = (uint*)bp->data;
    for(j = 0; j < NINDIRECT; j++){
      if(a[j]){
        bp2 = bread(ip->dev, a[j]);
        uint *a2 = (uint*)bp2->data;
        for(int k = 0; k < NINDIRECT; k++){
          if(a2[k])
            bfree(ip->dev, a2[k]);
        }
        brelse(bp2);
        bfree(ip->dev, a[j]);
      }
    }
    brelse(bp);
    bfree(ip->dev, ip->addrs[NDIRECT+2]);
    ip->addrs[NDIRECT+2] = 0;
  }

  ip->size = 0;
  iupdate(ip);
}
```
### Implementation 2 : Symbolic Links
#### 2.1 kernel/fs.c/namex()
```c
// Look up and return the inode for a path name.
// If parent != 0, return the inode for the parent and copy the final
// path element into name, which must have room for DIRSIZ bytes.
// Must be called inside a transaction since it calls iput().
static struct inode*
namex(char *path, int nameiparent, char *name)
{
  // TODO: Symbolic Link to Directories
  // Modify this function to deal with symbolic links to directories.
  struct inode *ip, *next;

  if(*path == '/') // absolute path 從根目錄開始
    ip = iget(ROOTDEV, ROOTINO);
  else // 相對路徑從 current directory 開始
    ip = idup(myproc()->cwd);

  while((path = skipelem(path, name)) != 0){ // 隨著路徑層層往下找
    ilock(ip);
    int depth = 0 ;
    // Symlink handling
    while(ip->type == T_SYMLINK )
    {
      // depth threashold = 5 (cycle detection simplicity)
      if (depth >= 5 )
      {
        iunlockput(ip);
        end_op();
        return 0 ; 
      }
      char linkpath[MAXPATH];
      // 1. 讀取符號連結中的路徑
      if (readi(ip, 0, (uint64)linkpath, 0, MAXPATH) < 0 ) 
      {
        iunlockput(ip);
        end_op();
        return 0;
      }
      linkpath[MAXPATH - 1] = '\0'; // 確保字串結束
      iunlockput(ip); // 釋放當前的 inode

      // 2. 根據讀取到的路徑尋找對應的 inode
      if ((ip = namei(linkpath)) == 0) 
      {
        end_op();
        return 0;
      }
      ilock(ip); // 鎖定新的 inode

      depth++;
    }

    if(ip->type != T_DIR){ // 檢查是否是目錄
      iunlockput(ip);
      return 0;
    }
    if(nameiparent && *path == '\0'){ // 是否走到路徑的最後一層
      // Stop one level early.
      iunlock(ip);
      return ip;
    }
    if((next = dirlookup(ip, name, 0)) == 0){ // 去找下一層
      iunlockput(ip);
      return 0;
    }
    iunlockput(ip);
    ip = next;
  }
  if(nameiparent){
    iput(ip);
    return 0;
  }
  return ip;
}
```
#### 2.2 kernel/sysfile.c/sys_open()
> 透過 `sys_open()` kernel 將 inode 包進 struct file 並加入 perprocess open file table 上後回報 fd(及 file table index)
> 而因為我們在 xv6 新增了 symbolic links 因此需檢查是否是 Symlink，若是，需要去指向真正的檔案
```c

uint64
sys_open(void)
{
  // TODO: Symbolic links to Files
  // open() should handle symbolic link
  // If the file is a symbolic link, and O_NOFOLLOW is not specified,
  // then you should read the path in the symbolic link,
  // and return the corresponding file.

  // ... (變數宣告) ...

  // 1. 取得 file path
  if((n = argstr(0, path, MAXPATH)) < 0)
    return -1;

  begin_op();

  if(omode & O_CREATE){
    ip = create(path, T_FILE, 0, 0);
    if(ip == 0){
      end_op();
      return -1;
    }
  } else {
    if((ip = namei(path)) == 0){
      end_op();
      return -1;
    }
    ilock(ip);
    if(ip->type == T_DIR && omode != O_RDONLY){
      iunlockput(ip);
      end_op();
      return -1;
    }
  }

  // symlink handling
  int depth = 0 ;
  while(ip->type == T_SYMLINK )
  {
    // 是否可以追蹤
    if (omode & O_NOFOLLOW)
    {
      iunlockput(ip);
      end_op();
      return -2 ; 
    }
    if (depth >= 5 )
    {
      iunlockput(ip);
      end_op();
      return -3 ; 
    }
    char linkpath[MAXPATH];
    // 1. 讀取符號連結中的路徑
    if (readi(ip, 0, (uint64)linkpath, 0, MAXPATH) < 0 ) 
    {
      iunlockput(ip);
      end_op();
      return -1;
    }
    linkpath[MAXPATH - 1] = '\0'; // 確保字串結束
    iunlockput(ip); // 釋放當前的 inode

    // 2. 根據讀取到的路徑尋找對應的 inode
    if ((ip = namei(linkpath)) == 0) 
    {
      end_op();
      return -1;
    }
    ilock(ip); // 鎖定新的 inode

    depth++;
  }

  if(ip->type == T_DEVICE && (ip->major < 0 || ip->major >= NDEV)){
    iunlockput(ip);
    end_op();
    return -1;
  }
  if((f = filealloc()) == 0 || (fd = fdalloc(f)) < 0){
    if(f)
      fileclose(f);
    iunlockput(ip);
    end_op();
    return -1;
  }

  if(ip->type == T_DEVICE){
    f->type = FD_DEVICE;
    f->major = ip->major;
  } else {
    f->type = FD_INODE;
    f->off = 0;
  }
  f->ip = ip;
  f->readable = !(omode & O_WRONLY);
  f->writable = (omode & O_WRONLY) || (omode & O_RDWR);

  if((omode & O_TRUNC) && ip->type == T_FILE){
    itrunc(ip);
  }
  iunlock(ip);
  end_op();

  return fd;
}
```
#### 2.3 kernel/sysfile.c/sys_chdir()
> `sys_chdir()` 實作了 shell 中的 `cd` functionality ，將 current dir inode 換成要去的 dir inode
> 由於 namex 中已經實作了 namex 的遞迴查找所以這裡不用更改
```c
uint64
sys_chdir(void)
{
  // TODO: Symbolic Link to Directories
  // You can modify this to cd into a symbolic link
  // The modification may not be necessary,
  // depending on you implementation.
  char path[MAXPATH];
  struct inode *ip;
  struct proc *p = myproc();
  
  begin_op();
  if(argstr(0, path, MAXPATH) < 0 || (ip = namei(path)) == 0){
    end_op();
    return -1;
  }
  ilock(ip);
  if(ip->type != T_DIR){
    iunlockput(ip);
    end_op();
    return -1;
  }
  iunlock(ip);
  iput(p->cwd);
  end_op();
  p->cwd = ip;
  return 0;
}
```

#### 2.4 kernel/sysfile.c/sys_symlink()
> 實作 `sys_symlink()` 系統呼叫，建立一個新的 Inode 標記為捷徑，並把目標路徑寫入該 Inode
> ex : `ln -s /readme.txt README`

```c
uint64
sys_symlink(void)
{
  // TODO: symbolic link
  // You should implement this symlink system call.
  char target[MAXPATH], path[MAXPATH];
  //int fd;
  //struct file *f;
  struct inode *ip;

  // 1. 取得參數
  // target 會拿到實際的 path
  // path 為捷徑的名稱
  if(argstr(0, target, MAXPATH) < 0 || argstr(1, path, MAXPATH) < 0)
    return -1;
  
  begin_op();
  ip = create(path, T_SYMLINK, 0, 0); // 建立一個新的 inode 標記為捷徑
  if(ip == 0){
    end_op();
    return -1;
  }
  // 2. 將目標路徑 (target) 寫入這個新 inode 的資料區塊中
  if(writei(ip, 0, (uint64)target, 0, strlen(target) + 1) < 0) {
    // 如果寫入失敗，需要清理並釋放剛建立的 inode
    iunlockput(ip);
    end_op();
    return -1;
  }

  iunlock(ip);
  end_op();
  //panic("You should implement symlink system call.");

  //return fd;
  return 0;
}
```



