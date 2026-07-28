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
} kmem;

/*给每个物理页表都维护一个引用次数，只有当引用次数归零后才可释放该页面*/
#define TOTAL_PG_COUNT ((PHYSTOP - KERNBASE) / PGSIZE)
#define PA2PG(p) ((p - KERNBASE) / PGSIZE)
#define PA2PG_REF(p) page_ref_times[PA2PG((uint64)p)]

struct spinlock page_ref_lock;       // 防止同时操作page_ref_times导致出错
int page_ref_times[TOTAL_PG_COUNT];  // 全局变量初始全为0

void kinit() {
  initlock(&kmem.lock, "kmem");
  initlock(&page_ref_lock, "PGref");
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

  if (((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  // 需要先获取锁才能进行操作
  acquire(&page_ref_lock);
  // 只有当当前页面没有引用时，才能够被清空与释放
  PA2PG_REF(pa)--;
  if (PA2PG_REF(pa) <= 0) {
    // Fill with junk to catch dangling refs.
    memset(pa, 1, PGSIZE);

    r = (struct run*)pa;

    acquire(&kmem.lock);

    r->next = kmem.freelist;
    kmem.freelist = r;

    release(&kmem.lock);
  }
  release(&page_ref_lock);
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.
void* kalloc(void) {
  struct run* r;

  acquire(&kmem.lock);
  r = kmem.freelist;
  if (r) kmem.freelist = r->next;
  release(&kmem.lock);

  if (r) {
    memset((char*)r, 5, PGSIZE);  // fill with junk
    PA2PG_REF(r) = 1;
    // 这里不需要锁，因为前面的kmem.lock已经确保不可能同时获取两个相同的r
  }
  return (void*)r;
}

// 发生了fork,引用计数+1
void kref_grow(void* pa) {
  acquire(&page_ref_lock);
  PA2PG_REF(pa)++;
  release(&page_ref_lock);
}
int get_page_ref(void* pa) { return PA2PG_REF(pa); }
