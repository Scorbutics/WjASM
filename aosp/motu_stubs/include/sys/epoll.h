// motu wasm build: no epoll in a page. Callers link; every call fails with ENOSYS.
#pragma once
#include <errno.h>
#include <stdint.h>
#define EPOLLIN 0x001
#define EPOLLOUT 0x004
#define EPOLLERR 0x008
#define EPOLLHUP 0x010
#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3
#define EPOLL_CLOEXEC 02000000
typedef union epoll_data { void* ptr; int fd; uint32_t u32; uint64_t u64; } epoll_data_t;
struct epoll_event { uint32_t events; epoll_data_t data; };
static inline int epoll_create1(int f) { (void)f; errno = ENOSYS; return -1; }
static inline int epoll_create(int s) { (void)s; errno = ENOSYS; return -1; }
static inline int epoll_ctl(int a, int b, int c, struct epoll_event* e) { (void)a; (void)b; (void)c; (void)e; errno = ENOSYS; return -1; }
static inline int epoll_wait(int a, struct epoll_event* e, int m, int t) { (void)a; (void)e; (void)m; (void)t; errno = ENOSYS; return -1; }
