#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"
#include "net.h"

// xv6's ethernet and IP addresses
static uint8 local_mac[ETHADDR_LEN] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
static uint32 local_ip = MAKE_IP_ADDR(10, 0, 2, 15);

// qemu host's ethernet address.
static uint8 host_mac[ETHADDR_LEN] = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x02};

static struct spinlock netlock;

struct {
  short port;
  int tail;  // 指向队列中下一个可写入的空闲位置，这种队列会有一个哨兵位被浪费
  int head;  // 指向队列中第一个有效元素
  struct spinlock port_lock;

  struct packet pk_ring[PACKET_RING_SIZE];
} port_list[MAX_PORT];

void netinit(void) {
  initlock(&netlock, "netlock");
  // 初始化整个端口列表
  memset(port_list, 0, sizeof(port_list));
  for (int i = 0; i < MAX_PORT; ++i) {
    initlock(&port_list[i].port_lock, "port_lock");
  }
}

//
// bind(int port)
// prepare to receive UDP packets address to the port,
// i.e. allocate any queues &c needed.
//
uint64 sys_bind(void) {
  //
  // Your code here.
  //
  int port;
  argint(0, &port);

  // 找到一个空的端口信息表
  for (int i = 0; i < MAX_PORT; ++i) {
    acquire(&port_list[i].port_lock);
    if (port_list[i].port != 0) {
      // 这张表已经被占用了
      release(&port_list[i].port_lock);
      continue;
    }
    // 初始化列表中的所有信息
    port_list[i].head = 0;
    port_list[i].tail = 0;
    port_list[i].port = port;
    memset(port_list[i].pk_ring, 0, sizeof(port_list[i].pk_ring));
    release(&port_list[i].port_lock);
    return 0;
  }
  // 找不到则返回-1
  return -1;
}

//
// unbind(int port)
// release any resources previously created by bind(port);
// from now on UDP packets addressed to port should be dropped.
//
uint64 sys_unbind(void) {
  //
  // Optional: Your code here.
  //

  return 0;
}

//
// recv(short dport, int *src, short *sport, char *buf, int maxlen)
// if there's a received UDP packet already queued that was
// addressed to dport, then return it.
// otherwise wait for such a packet.
//
// sets *src to the IP source address.
// sets *sport to the UDP source port.
// copies up to maxlen bytes of UDP payload to buf.
// returns the number of bytes copied,
// and -1 if there was an error.
//
// dport, *src, and *sport are host byte order.
// bind(dport) must previously have been called.
//
uint64 sys_recv(void) {
  //
  // Your code here.
  //

  struct proc* p = myproc();
  // 类型跟packet中的不一样，因为读入参数的argint()/argaddr()格式要求严格
  int dport;
  uint64 src_ip;
  uint64 sport;
  uint64 buf;
  int maxlen;
  int index = -1;

  argint(0, &dport);
  argaddr(1, &src_ip);
  argaddr(2, &sport);
  argaddr(3, &buf);
  argint(4, &maxlen);
  // 找到对应端口的列表
  for (int i = 0; i < MAX_PORT; ++i) {
    acquire(&port_list[i].port_lock);
    if (port_list[i].port == dport) {
      index = i;  // 在当前的映射列表中找到对应的端口
      release(&port_list[i].port_lock);
      break;
    } else {
      release(&port_list[i].port_lock);
    }
  }
  if (index == -1) {
    return -1;  // 没有找到对应的端口信息
  }

  acquire(&port_list[index].port_lock);  // 持有锁，准备检查共享资源

  while (port_list[index].head == port_list[index].tail) {
    // 当前列表为空
    sleep(&port_list[index], &port_list[index].port_lock);
    // 醒来后，回到 while 重新检查条件，确保真的非空(有可能多CPU同时唤醒)
  }

  // 从内核空间复制到用户空间
  int head = port_list[index].head;
  copyout(p->pagetable, sport, (char*)&port_list[index].pk_ring[head].sport,
          sizeof(uint16));
  copyout(p->pagetable, src_ip, (char*)&port_list[index].pk_ring[head].src_ip,
          sizeof(uint32));
  // 复制较短的长度
  maxlen = (maxlen > port_list[index].pk_ring[head].len)
               ? port_list[index].pk_ring[head].len
               : maxlen;
  copyout(p->pagetable, buf, (char*)port_list[index].pk_ring[head].UDP_Payload,
          maxlen);
  // 释放整个帧占用的空间
  kfree((void*)port_list[index].pk_ring[head].total_buf);

  port_list[index].head = (head + 1) % PACKET_RING_SIZE;

  release(&port_list[index].port_lock);
  return maxlen;
}

// This code is lifted from FreeBSD's ping.c, and is copyright by the Regents
// of the University of California.
static unsigned short in_cksum(const unsigned char* addr, int len) {
  int nleft = len;
  const unsigned short* w = (const unsigned short*)addr;
  unsigned int sum = 0;
  unsigned short answer = 0;

  /*
   * Our algorithm is simple, using a 32 bit accumulator (sum), we add
   * sequential 16 bit words to it, and at the end, fold back all the
   * carry bits from the top 16 bits into the lower 16 bits.
   */
  while (nleft > 1) {
    sum += *w++;
    nleft -= 2;
  }

  /* mop up an odd byte, if necessary */
  if (nleft == 1) {
    *(unsigned char*)(&answer) = *(const unsigned char*)w;
    sum += answer;
  }

  /* add back carry outs from top 16 bits to low 16 bits */
  sum = (sum & 0xffff) + (sum >> 16);
  sum += (sum >> 16);
  /* guaranteed now that the lower 16 bits of sum are correct */

  answer = ~sum; /* truncate to 16 bits */
  return answer;
}

//
// send(int sport, int dst, int dport, char *buf, int len)
//
uint64 sys_send(void) {
  struct proc* p = myproc();
  int sport;
  int dst;
  int dport;
  uint64 bufaddr;
  int len;

  argint(0, &sport);
  argint(1, &dst);
  argint(2, &dport);
  argaddr(3, &bufaddr);
  argint(4, &len);

  int total = len + sizeof(struct eth) + sizeof(struct ip) + sizeof(struct udp);
  if (total > PGSIZE) return -1;

  char* buf = kalloc();
  if (buf == 0) {
    printf("sys_send: kalloc failed\n");
    return -1;
  }
  memset(buf, 0, PGSIZE);

  struct eth* eth = (struct eth*)buf;
  memmove(eth->dhost, host_mac, ETHADDR_LEN);
  memmove(eth->shost, local_mac, ETHADDR_LEN);
  eth->type = htons(ETHTYPE_IP);

  struct ip* ip = (struct ip*)(eth + 1);
  ip->ip_vhl = 0x45;  // version 4, header length 4*5
  ip->ip_tos = 0;
  ip->ip_len = htons(sizeof(struct ip) + sizeof(struct udp) + len);
  ip->ip_id = 0;
  ip->ip_off = 0;
  ip->ip_ttl = 100;
  ip->ip_p = IPPROTO_UDP;
  ip->ip_src = htonl(local_ip);
  ip->ip_dst = htonl(dst);
  ip->ip_sum = in_cksum((unsigned char*)ip, sizeof(*ip));

  struct udp* udp = (struct udp*)(ip + 1);
  udp->sport = htons(sport);
  udp->dport = htons(dport);
  udp->ulen = htons(len + sizeof(struct udp));

  char* payload = (char*)(udp + 1);
  if (copyin(p->pagetable, payload, bufaddr, len) < 0) {
    kfree(buf);
    printf("send: copyin failed\n");
    return -1;
  }

  e1000_transmit(buf, total);

  return 0;
}
void udp_rx(char* buf, int len);
void ip_rx(char* buf, int len) {
  // don't delete this printf; make grade depends on it.
  static int seen_ip = 0;
  if (seen_ip == 0) printf("ip_rx: received an IP packet\n");
  seen_ip = 1;

  //
  // Your code here.
  //

  struct eth* eth = (struct eth*)buf;
  struct ip* ip = (struct ip*)(eth + 1);
  // 从中解析出ip数据包，这里的(eth + 1)指的是跳过14个字节的以太网帧头部
  switch (ip->ip_p) {
    case IPPROTO_UDP: {
      udp_rx(buf, len);
      break;
    }

    default:
      kfree((void*)buf);  // 本次实验只做UDP，其他类型的直接丢弃
      break;
  }
}
void udp_rx(char* buf, int len) {
  struct eth* eth = (struct eth*)buf;
  struct ip* ip = (struct ip*)(eth + 1);
  struct udp* udp = (struct udp*)(ip + 1);
  // 从中解析出udp报文，这里的(ip + 1)指的是跳过20个字节的ip数据包头部

  // 由于大端序/小端序问题，需要重新排列字节
  uint32 src_ip = ntohl(ip->ip_src);
  uint16 dport = ntohs(udp->dport);
  uint16 sport = ntohs(udp->sport);
  uint16 ulen = ntohs(udp->ulen) - sizeof(struct udp);  // 需要减去头部长度

  int index = -1;
  for (int i = 0; i < MAX_PORT; ++i) {
    acquire(&port_list[i].port_lock);
    if (port_list[i].port == dport) {
      index = i;  // 在当前的映射列表中找到对应的端口
      release(&port_list[i].port_lock);
      break;
    } else {
      release(&port_list[i].port_lock);
    }
  }
  if (index == -1) {
    kfree((void*)buf);  // 没申请过对应的端口，直接丢弃完整的帧
    return;
  }
  acquire(&port_list[index].port_lock);
  // 注意队列的实现方式，当前队列会占用一个额外的哨兵位
  int list_index = port_list[index].tail;

  if ((list_index + 1) % PACKET_RING_SIZE == port_list[index].head) {
    // 当前待处理队列满了，直接丢弃该帧
    kfree((void*)buf);
    release(&port_list[index].port_lock);
    return;
  }
  // 将所需信息进行存储
  port_list[index].pk_ring[list_index].len = ulen;
  port_list[index].pk_ring[list_index].src_ip = src_ip;
  port_list[index].pk_ring[list_index].UDP_Payload = (char*)(udp + 1);
  port_list[index].pk_ring[list_index].total_buf = buf;
  port_list[index].pk_ring[list_index].sport = sport;
  // 更新当前列表尾部
  port_list[index].tail = (list_index + 1) % PACKET_RING_SIZE;
  release(&port_list[index].port_lock);

  // 唤醒可能正在等待的sys_recv
  wakeup(&port_list[index]);
  return;
}

//
// send an ARP reply packet to tell qemu to map
// xv6's ip address to its ethernet address.
// this is the bare minimum needed to persuade
// qemu to send IP packets to xv6; the real ARP
// protocol is more complex.
//
void arp_rx(char* inbuf) {
  static int seen_arp = 0;

  if (seen_arp) {
    kfree(inbuf);
    return;
  }
  printf("arp_rx: received an ARP packet\n");
  seen_arp = 1;

  struct eth* ineth = (struct eth*)inbuf;
  struct arp* inarp = (struct arp*)(ineth + 1);

  char* buf = kalloc();
  if (buf == 0) panic("send_arp_reply");

  struct eth* eth = (struct eth*)buf;
  memmove(eth->dhost, ineth->shost,
          ETHADDR_LEN);  // ethernet destination = query source
  memmove(eth->shost, local_mac,
          ETHADDR_LEN);  // ethernet source = xv6's ethernet address
  eth->type = htons(ETHTYPE_ARP);

  struct arp* arp = (struct arp*)(eth + 1);
  arp->hrd = htons(ARP_HRD_ETHER);
  arp->pro = htons(ETHTYPE_IP);
  arp->hln = ETHADDR_LEN;
  arp->pln = sizeof(uint32);
  arp->op = htons(ARP_OP_REPLY);

  memmove(arp->sha, local_mac, ETHADDR_LEN);
  arp->sip = htonl(local_ip);
  memmove(arp->tha, ineth->shost, ETHADDR_LEN);
  arp->tip = inarp->sip;

  e1000_transmit(buf, sizeof(*eth) + sizeof(*arp));

  kfree(inbuf);
}

void net_rx(char* buf, int len) {
  struct eth* eth = (struct eth*)buf;

  if (len >= sizeof(struct eth) + sizeof(struct arp) &&
      ntohs(eth->type) == ETHTYPE_ARP) {
    arp_rx(buf);
  } else if (len >= sizeof(struct eth) + sizeof(struct ip) &&
             ntohs(eth->type) == ETHTYPE_IP) {
    ip_rx(buf, len);
  } else {
    kfree(buf);
  }
}
