//
// File-system system calls.
// Mostly argument checking, since we don't trust
// user code, and calls into file.c and fs.c.
//

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"
#include "fcntl.h"

// Fetch the nth word-sized system call argument as a file descriptor
// and return both the descriptor and the corresponding struct file.
static int argfd(int n, int* pfd, struct file** pf) {
  int fd;
  struct file* f;

  argint(n, &fd);
  if (fd < 0 || fd >= NOFILE || (f = myproc()->ofile[fd]) == 0) return -1;
  if (pfd) *pfd = fd;
  if (pf) *pf = f;
  return 0;
}

// Allocate a file descriptor for the given file.
// Takes over file reference from caller on success.
static int fdalloc(struct file* f) {
  int fd;
  struct proc* p = myproc();

  for (fd = 0; fd < NOFILE; fd++) {
    if (p->ofile[fd] == 0) {
      p->ofile[fd] = f;
      return fd;
    }
  }
  return -1;
}

uint64 sys_dup(void) {
  struct file* f;
  int fd;

  if (argfd(0, 0, &f) < 0) return -1;
  if ((fd = fdalloc(f)) < 0) return -1;
  filedup(f);
  return fd;
}

uint64 sys_read(void) {
  struct file* f;
  int n;
  uint64 p;

  argaddr(1, &p);
  argint(2, &n);
  if (argfd(0, 0, &f) < 0) return -1;
  return fileread(f, p, n);
}

uint64 sys_write(void) {
  struct file* f;
  int n;
  uint64 p;

  argaddr(1, &p);
  argint(2, &n);
  if (argfd(0, 0, &f) < 0) return -1;

  return filewrite(f, p, n);
}

uint64 sys_close(void) {
  int fd;
  struct file* f;

  if (argfd(0, &fd, &f) < 0) return -1;
  myproc()->ofile[fd] = 0;
  fileclose(f);
  return 0;
}

uint64 sys_fstat(void) {
  struct file* f;
  uint64 st;  // user pointer to struct stat

  argaddr(1, &st);
  if (argfd(0, 0, &f) < 0) return -1;
  return filestat(f, st);
}

// Create the path new as a link to the same inode as old.
uint64 sys_link(void) {
  char name[DIRSIZ], new[MAXPATH], old[MAXPATH];
  struct inode *dp, *ip;

  if (argstr(0, old, MAXPATH) < 0 || argstr(1, new, MAXPATH) < 0) return -1;

  begin_op();
  if ((ip = namei(old)) == 0) {
    end_op();
    return -1;
  }

  ilock(ip);
  if (ip->type == T_DIR) {
    iunlockput(ip);
    end_op();
    return -1;
  }

  ip->nlink++;
  iupdate(ip);
  iunlock(ip);

  if ((dp = nameiparent(new, name)) == 0) goto bad;
  ilock(dp);
  if (dp->dev != ip->dev || dirlink(dp, name, ip->inum) < 0) {
    iunlockput(dp);
    goto bad;
  }
  iunlockput(dp);
  iput(ip);

  end_op();

  return 0;

bad:
  ilock(ip);
  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);
  end_op();
  return -1;
}

// Is the directory dp empty except for "." and ".." ?
static int isdirempty(struct inode* dp) {
  int off;
  struct dirent de;

  for (off = 2 * sizeof(de); off < dp->size; off += sizeof(de)) {
    if (readi(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
      panic("isdirempty: readi");
    if (de.inum != 0) return 0;
  }
  return 1;
}

uint64 sys_unlink(void) {
  struct inode *ip, *dp;
  struct dirent de;
  char name[DIRSIZ], path[MAXPATH];
  uint off;

  if (argstr(0, path, MAXPATH) < 0) return -1;

  begin_op();
  if ((dp = nameiparent(path, name)) == 0) {
    end_op();
    return -1;
  }

  ilock(dp);

  // Cannot unlink "." or "..".
  if (namecmp(name, ".") == 0 || namecmp(name, "..") == 0) goto bad;

  if ((ip = dirlookup(dp, name, &off)) == 0) goto bad;
  ilock(ip);

  if (ip->nlink < 1) panic("unlink: nlink < 1");
  if (ip->type == T_DIR && !isdirempty(ip)) {
    iunlockput(ip);
    goto bad;
  }

  memset(&de, 0, sizeof(de));
  if (writei(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
    panic("unlink: writei");
  if (ip->type == T_DIR) {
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

static struct inode* create(char* path, short type, short major, short minor) {
  struct inode *ip, *dp;
  char name[DIRSIZ];

  if ((dp = nameiparent(path, name)) == 0) return 0;

  ilock(dp);

  if ((ip = dirlookup(dp, name, 0)) != 0) {
    iunlockput(dp);
    ilock(ip);
    if (type == T_FILE && (ip->type == T_FILE || ip->type == T_DEVICE))
      return ip;
    iunlockput(ip);
    return 0;
  }

  if ((ip = ialloc(dp->dev, type)) == 0) {
    iunlockput(dp);
    return 0;
  }

  ilock(ip);
  ip->major = major;
  ip->minor = minor;
  ip->nlink = 1;
  iupdate(ip);

  if (type == T_DIR) {  // Create . and .. entries.
    // No ip->nlink++ for ".": avoid cyclic ref count.
    if (dirlink(ip, ".", ip->inum) < 0 || dirlink(ip, "..", dp->inum) < 0)
      goto fail;
  }

  if (dirlink(dp, name, ip->inum) < 0) goto fail;

  if (type == T_DIR) {
    // now that success is guaranteed:
    dp->nlink++;  // for ".."
    iupdate(dp);
  }

  iunlockput(dp);

  return ip;

fail:
  // something went wrong. de-allocate ip.
  ip->nlink = 0;
  iupdate(ip);
  iunlockput(ip);
  iunlockput(dp);
  return 0;
}

uint64 sys_open(void) {
  char path[MAXPATH];
  int fd, omode;
  struct file* f;
  struct inode* ip;
  int n;

  argint(1, &omode);
  if ((n = argstr(0, path, MAXPATH)) < 0) return -1;

  begin_op();

  if (omode & O_CREATE) {
    ip = create(path, T_FILE, 0, 0);
    if (ip == 0) {
      end_op();
      return -1;
    }
  } else {
    if ((ip = namei(path)) == 0) {
      end_op();
      return -1;
    }
    ilock(ip);
    if (ip->type == T_DIR && omode != O_RDONLY) {
      iunlockput(ip);
      end_op();
      return -1;
    }
  }

  if (ip->type == T_DEVICE && (ip->major < 0 || ip->major >= NDEV)) {
    iunlockput(ip);
    end_op();
    return -1;
  }

  if ((f = filealloc()) == 0 || (fd = fdalloc(f)) < 0) {
    if (f) fileclose(f);
    iunlockput(ip);
    end_op();
    return -1;
  }

  if (ip->type == T_DEVICE) {
    f->type = FD_DEVICE;
    f->major = ip->major;
  } else {
    f->type = FD_INODE;
    f->off = 0;
  }
  f->ip = ip;
  f->readable = !(omode & O_WRONLY);
  f->writable = (omode & O_WRONLY) || (omode & O_RDWR);

  if ((omode & O_TRUNC) && ip->type == T_FILE) {
    itrunc(ip);
  }

  iunlock(ip);
  end_op();

  return fd;
}

uint64 sys_mkdir(void) {
  char path[MAXPATH];
  struct inode* ip;

  begin_op();
  if (argstr(0, path, MAXPATH) < 0 || (ip = create(path, T_DIR, 0, 0)) == 0) {
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

uint64 sys_mknod(void) {
  struct inode* ip;
  char path[MAXPATH];
  int major, minor;

  begin_op();
  argint(1, &major);
  argint(2, &minor);
  if ((argstr(0, path, MAXPATH)) < 0 ||
      (ip = create(path, T_DEVICE, major, minor)) == 0) {
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

uint64 sys_chdir(void) {
  char path[MAXPATH];
  struct inode* ip;
  struct proc* p = myproc();

  begin_op();
  if (argstr(0, path, MAXPATH) < 0 || (ip = namei(path)) == 0) {
    end_op();
    return -1;
  }
  ilock(ip);
  if (ip->type != T_DIR) {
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

uint64 sys_exec(void) {
  char path[MAXPATH], *argv[MAXARG];
  int i;
  uint64 uargv, uarg;

  argaddr(1, &uargv);
  if (argstr(0, path, MAXPATH) < 0) {
    return -1;
  }
  memset(argv, 0, sizeof(argv));
  for (i = 0;; i++) {
    if (i >= NELEM(argv)) {
      goto bad;
    }
    if (fetchaddr(uargv + sizeof(uint64) * i, (uint64*)&uarg) < 0) {
      goto bad;
    }
    if (uarg == 0) {
      argv[i] = 0;
      break;
    }
    argv[i] = kalloc();
    if (argv[i] == 0) goto bad;
    if (fetchstr(uarg, argv[i], PGSIZE) < 0) goto bad;
  }

  int ret = kexec(path, argv);

  for (i = 0; i < NELEM(argv) && argv[i] != 0; i++) kfree(argv[i]);

  return ret;

bad:
  for (i = 0; i < NELEM(argv) && argv[i] != 0; i++) kfree(argv[i]);
  return -1;
}

uint64 sys_pipe(void) {
  uint64 fdarray;  // user pointer to array of two integers
  struct file *rf, *wf;
  int fd0, fd1;
  struct proc* p = myproc();

  argaddr(0, &fdarray);
  if (pipealloc(&rf, &wf) < 0) return -1;
  fd0 = -1;
  if ((fd0 = fdalloc(rf)) < 0 || (fd1 = fdalloc(wf)) < 0) {
    if (fd0 >= 0) p->ofile[fd0] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  if (copyout(p->pagetable, fdarray, (char*)&fd0, sizeof(fd0)) < 0 ||
      copyout(p->pagetable, fdarray + sizeof(fd0), (char*)&fd1, sizeof(fd1)) <
          0) {
    p->ofile[fd0] = 0;
    p->ofile[fd1] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  return 0;
}
static void update_vma_loc(struct proc* p) {
  p->vma_loc = MAXVA - 2 * PGSIZE;  // 初始值设为最大值
  // 更新为全局最小值
  for (int i = 0; i < MAX_VMA; ++i) {
    if (p->vma[i].used == 1) {
      p->vma_loc = (p->vma_loc > p->vma[i].addr) ? p->vma[i].addr : p->vma_loc;
    }
  }
}
uint64 sys_mmap(void) {
  uint64 FAIL = 0xffffffffffffffff;

  struct proc* p = myproc();

  uint64 addr;        // 记录该段映射在进程虚拟地址空间中的起始虚拟地址
  unsigned long len;  // 记录该段映射的总字节数
  int prot;           // 用于设置PTE的权限
  int flags;          // 决定对内存的修改是否写回文件
  int fd;             // 传入的参数
  struct file* f;     // 以便在缺页中断时进行文件读取
  uint64 offset;      // 用于计算缺页中断时读取的文件位置

  // 读取参数
  argaddr(0, &addr);
  argaddr(1, &len);
  argint(2, &prot);
  argint(3, &flags);
  argaddr(5, &offset);
  if (argfd(4, &fd, &f) < 0) return FAIL;
  if (offset % PGSIZE != 0) return FAIL;

  // 检查读写权限
  if ((!f->readable && (prot & PROT_READ)))
    return FAIL;  // 如果文件不让读，并且当前进程希望读，直接拒绝

  if ((!f->writable && (prot & PROT_WRITE) && (flags & MAP_SHARED)))
    return FAIL;  // 如果当前文件不让写，并且当前进程需要公开写回，直接拒绝(不禁止私自写回，这会新建一个进程独享页面)

  // 检查当前空闲的地址空间是否足够容纳请求的映射长度
  // vma_loc是当前vma占用的最低地址(初始值为TRAPFRAME)
  // 使用减法防止整形溢出
  len = PGROUNDUP(len);
  if (p->vma_loc - len < p->sz) return FAIL;

  // 寻找当前空闲的VMA槽位
  for (int i = 0; i < MAX_VMA; ++i) {
    if (p->vma[i].used == 1) continue;
    struct VMA* vma = &(p->vma[i]);
    vma->used = 1;
    vma->addr = p->vma_loc - len;
    p->vma_loc = vma->addr;  // 更新当前vma占用的最低地址
    vma->len = len;
    vma->prot = prot;
    vma->flags = flags;
    vma->f = f;
    filedup(f);  // 增加文件的引用数,防止mmap生效时文件被关闭
    vma->offset = offset;
    return vma->addr;
  }
  // 如果没有空闲VMA，则失败
  return FAIL;
}

uint64 sys_munmap(void) {
  uint64 FAIL = 0xffffffffffffffff;
  uint64 addr;
  unsigned long len;
  uint64 pa;
  struct proc* p = myproc();

  argaddr(0, &addr);
  argaddr(1, &len);

  if (addr % PGSIZE) return FAIL;

  struct VMA* vma = 0;
  for (int i = 0; i < MAX_VMA; ++i) {
    if (p->vma[i].used && p->vma[i].addr <= addr &&
        p->vma[i].addr + p->vma[i].len >= addr + len) {
      vma = &(p->vma[i]);
      break;
    }
  }
  if (vma == 0) return FAIL;

  for (uint64 va = addr; va < addr + len; va += PGSIZE) {
    pa = walkaddr(p->pagetable, va);  // 获取物理地址
    if (pa == 0) continue;
    // 如果是共享映射且可写，需要写回文件
    if ((vma->flags & MAP_SHARED) && (vma->prot & PROT_WRITE)) {
      struct inode* ip = vma->f->ip;
      begin_op();
      ilock(ip);
      int n = PGSIZE;  // 即将写入的字节数
      // 如果最后一页没有填满，则只需要写需要的长度
      int foff = va - vma->addr + vma->offset;
      if (foff < ip->size) {
        n = PGSIZE;
        if (foff + n > ip->size) n = ip->size - foff;

        // 执行文件写入
        writei(ip, 0, pa, foff, n);
      }
      iunlock(ip);
      end_op();
    }
    // 取消页表映射并释放物理页
    uvmunmap(p->pagetable, va, 1, 1);
  }
  // 调整vma占用空间
  if (vma->addr == addr && vma->len == len) {
    // 完全释放了
    fileclose(vma->f);
    vma->used = 0;
  } else if (vma->addr == addr) {
    // 释放底部
    vma->addr += len;
    vma->len -= len;
    vma->offset += len;
  } else if (vma->addr + vma->len == addr + len) {
    // 释放顶部
    vma->len -= len;
  } else {
    // 中间挖空，不应存在
    panic("sys_munmap():Remove the middle part");
  }
  update_vma_loc(p);
  return 0;
}