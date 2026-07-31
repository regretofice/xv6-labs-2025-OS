// Physical memory allocator, for user processes,
// kernel stacks, page-table pages,
// and pipe buffers. Allocates whole 4096-byte pages.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "riscv.h"
#include "defs.h"

void freerange(void* pa_start, void* pa_end);

extern char end[];  // first address after kernel.
                    // defined by kernel.ld.

struct run {
  struct run* next;
};

struct {
  struct spinlock lock;
  struct run* freelist;
} kmem[NCPU];

char* set_lock_name(char* lock_name, int num) {
  char* p = lock_name;
  char buf[16];
  int i = 0;
  for (; *p; ++p);  // 找到名字字符串末尾
  if (num == 0) {
    buf[i] = '0';
    ++i;
  } else {
    while (num) {
      buf[i] = num % 10 + '0';
      ++i;
      num /= 10;
    }
  }

  // 要先--i，因为当前的i是垃圾位
  for (--i; i >= 0; ++p, --i) {
    *p = buf[i];  // 将num转录到当前字符串结尾，
  }
  *p = '\0';
  return lock_name;
}

void kinit() {
  char lock_name[10] = "kmem";
  for (int i = 0; i < NCPU; ++i) {
    initlock(&kmem[i].lock,
             set_lock_name(lock_name, i));  // 为每个cpu单独设置锁
    // printf("%s\n", lock_name);
    lock_name[4] = '\0';
  }
  freerange(end, (void*)PHYSTOP);
}

void freerange(void* pa_start, void* pa_end) {
  char* p;
  p = (char*)PGROUNDUP((uint64)pa_start);
  for (; p + PGSIZE <= (char*)pa_end; p += PGSIZE) kfree(p);
}

// Free the page of physical memory pointed at by pa,
// which normally should have been returned by a
// call to kalloc().  (The exception is when
// initializing the allocator; see kinit above.)
void kfree(void* pa) {
  struct run* r;

  int cpu;
  push_off();  // 获取当前cpu 的id的过程中需要关闭中断,防止单核死锁

  cpu = cpuid();

  if (((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP) {
    pop_off();  // 报错前需要重新开启中断
    panic("kfree");
  }

  // Fill with junk to catch dangling refs.
  memset(pa, 1, PGSIZE);

  r = (struct run*)pa;

  acquire(&kmem[cpu].lock);
  r->next = kmem[cpu].freelist;
  kmem[cpu].freelist = r;
  release(&kmem[cpu].lock);

  pop_off();  // 重新开启中断
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.
void* kalloc(void) {
  struct run* r;
  int cpu;
  push_off();  // 获取当前cpu 的id的过程中需要关闭中断

  cpu = cpuid();

  acquire(&kmem[cpu].lock);
  r = kmem[cpu].freelist;
  if (r) kmem[cpu].freelist = r->next;
  release(&kmem[cpu].lock);

  if (!r) {
    // 当前cpu的列表空了，要去别的列表"偷"一个
    for (int i = 0; i < NCPU; ++i) {
      if (i == cpu) continue;  // 不需要再检查一次自己的列表了，因为关闭中断了

      // 尝试从别的cpu列表"偷"一个页面
      acquire(&kmem[i].lock);
      r = kmem[i].freelist;
      if (r) kmem[i].freelist = r->next;
      release(&kmem[i].lock);

      if (r) break;  // 偷到了直接退出
    }
  }

  // 有可能全部列表都被耗尽了，所以还是要检查当前的r是否存在
  if (r) memset((char*)r, 5, PGSIZE);  // fill with junk

  pop_off();  // 重新开启中断

  return (void*)r;
}
