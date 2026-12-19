// Option C: the rest of bionic, what a large library (an interpreter, a game engine) asks for: signals,
// mappings, semaphores, polling, sockets, the user and host databases, processes. Included after
// bionic_libc.inc, with the same conventions.
//
// What the host cannot do is answered as a restricted Android process would see it, with an errno value:
// no new process (fork, exec: ENOSYS), no terminals, no other users.
#include <arpa/inet.h>
#include <fnmatch.h>
#include <langinfo.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <regex.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <utime.h>

#include <set>

static_assert(sizeof(struct pollfd) == A64_SIZEOF_STRUCT_POLLFD && POLLIN == A64_POLLIN && POLLOUT == A64_POLLOUT);
static_assert(sizeof(struct sockaddr_in) == A64_SIZEOF_STRUCT_SOCKADDR_IN && AF_INET6 == A64_AF_INET6);
static_assert(sizeof(struct sockaddr_in6) == A64_SIZEOF_STRUCT_SOCKADDR_IN6 && SOL_SOCKET == A64_SOL_SOCKET);
static_assert(MSG_DONTWAIT == A64_MSG_DONTWAIT && MSG_NOSIGNAL == A64_MSG_NOSIGNAL && SOCK_CLOEXEC == A64_SOCK_CLOEXEC);

static uint64_t &at(uint64_t p, int off = 0) { return *(uint64_t *) (uintptr_t) (p + off); }
static int64_t now_ms() {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t) t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void check_size(uint64_t n, uint64_t size, const char *fn) {
  if (n > size) die("guest %s: buffer overflow (%llu > %llu)", fn, (unsigned long long) n, (unsigned long long) size);
}

// ---- signals ----
//
// Nothing interrupts translated code. A signal sent to the calling thread runs its handler at once; one sent
// to another thread waits until that thread blocks in (or enters) poll, select, sem_wait or a sleep, which
// then fail with EINTR, or unblocks it. That is what interpreters use them for.

struct Action {  // struct sigaction, as bionic lays it out
  int32_t flags;
  uint64_t handler, mask, restorer;
};
static_assert(sizeof(Action) == A64_SIZEOF_STRUCT_SIGACTION && offsetof(Action, handler) == A64_OFF_sigaction_sa_handler);
static_assert(offsetof(Action, mask) == A64_OFF_sigaction_sa_mask && A64_SIZEOF_SIGSET_T == 8);
static Action actions[65];
LASTING static std::mutex action_lock;

static uint64_t sig_bit(int s) { return 1ULL << (s - 1); }
static bool bad_signal(int s) { return s < 1 || s > 64; }

static void deliver(int s) {
  Thread *t = thread();
  Action a;
  {
    std::lock_guard<std::mutex> g(action_lock);
    a = actions[s];
    if (a.handler > 1 && (a.flags & (int) A64_SA_RESETHAND)) actions[s].handler = 0;
  }
  if (a.handler == 1) return;
  if (a.handler == 0) {
    if (s == A64_SIGCHLD || s == A64_SIGURG || s == A64_SIGWINCH || s == A64_SIGCONT) return;
    die("guest killed by signal %d", s);
  }
  uint64_t old = t->sigmask;
  t->sigmask |= a.mask | (a.flags & A64_SA_NODEFER ? 0 : sig_bit(s));
  alignas(16) uint8_t info[A64_SIZEOF_SIGINFO_T] = {}, context[4560] = {};  // siginfo_t; ucontext_t, empty
  memcpy(info, &s, 4);
  guest_call(a.handler, s, guest(info), guest(context));
  t->sigmask = old;
}
// Runs what is pending and not blocked. True if a handler ran.
static bool run_signals() {
  Thread *t = thread();
  bool ran = false;
  while (uint64_t ready = t->pending.load(std::memory_order_acquire) & ~t->sigmask) {
    int s = __builtin_ctzll(ready) + 1;
    t->pending.fetch_and(~sig_bit(s));
    bool handled;
    {
      std::lock_guard<std::mutex> g(action_lock);
      handled = actions[s].handler > 1;
    }
    deliver(s);
    ran |= handled;
  }
  return ran;
}
static int g_raise(int s) {
  if (bad_signal(s)) return errno_to_guest(EINVAL);
  thread()->pending.fetch_or(sig_bit(s));
  run_signals();
  return 0;
}
static int g_kill(int pid, int s) {
  if (s < 0 || s > 64) return (int) fail(EINVAL);
  if (pid != getpid() && pid != 0 && pid != -getpid()) return (int) fail(ESRCH);
  return s ? g_raise(s) : 0;
}
static int g_pthread_kill(uint64_t t, int s) {
  if (s < 0 || s > 64) return EINVAL;
  if (t == g_self()) return s ? g_raise(s) : 0;
  std::lock_guard<std::mutex> g(threads_lock);
  auto it = threads.find((pthread_t) (uintptr_t) t);
  if (it == threads.end()) return ESRCH;
  if (s) it->second->pending.fetch_or(sig_bit(s));
  return 0;
}
static int g_sigaction(int s, const Action *a, Action *old) {
  if (bad_signal(s) || ((s == A64_SIGKILL || s == A64_SIGSTOP) && a)) return (int) fail(EINVAL);
  std::lock_guard<std::mutex> g(action_lock);
  Action was = actions[s];
  if (a) actions[s] = *a;
  if (old) *old = was;
  return 0;
}
static uint64_t g_signal(int s, uint64_t handler) {
  Action a = {(int32_t) A64_SA_RESTART, handler, 0, 0}, old;
  return g_sigaction(s, &a, &old) ? ~0ULL : old.handler;
}
static int set_mask(int how, const uint64_t *set, uint64_t *old) {
  Thread *t = thread();
  uint64_t was = t->sigmask;
  if (set) {
    if (how == A64_SIG_BLOCK) t->sigmask |= *set;
    else if (how == A64_SIG_UNBLOCK) t->sigmask &= ~*set;
    else if (how == A64_SIG_SETMASK) t->sigmask = *set;
    else return EINVAL;
    t->sigmask &= ~(sig_bit(A64_SIGKILL) | sig_bit(A64_SIGSTOP));
  }
  if (old) *old = was;
  run_signals();
  return 0;
}
static int g_sigprocmask(int how, const uint64_t *set, uint64_t *old) {
  int r = set_mask(how, set, old);
  return r ? (int) fail(r) : 0;
}
static int g_sigaltstack(const uint64_t *, uint64_t *old) {  // accepted and not used: nothing overflows into it
  if (old) old[0] = 0, old[1] = A64_SS_DISABLE, old[2] = 0;
  return 0;
}

// Waits until ready() is true (1), a signal was handled (-1, EINTR) or ms is over (0); ms < 0: no limit.
template <typename F>
static int wait_until(int64_t ms, F ready) {
  int64_t end = ms < 0 ? INT64_MAX : now_ms() + ms;
  for (unsigned us = 200;; us = std::min(us * 2, 8000u)) {
    if (run_signals()) return (int) fail(EINTR);
    if (ready()) return 1;
    int64_t left = end - now_ms();
    if (left <= 0) return 0;
    usleep((unsigned) std::min<int64_t>(us, left * 1000));
  }
}

static void init_signals() {
  LIBCE("sigaction", g_sigaction);
  LIBCE("signal", g_signal);
  LIBC("raise", g_raise);
  LIBCE("kill", g_kill);
  LIBCE("killpg", +[](int pg, int s) { return g_kill(pg == getpid() ? 0 : pg, s); });
  LIBCP("pthread_kill", g_pthread_kill);
  LIBCP("pthread_sigmask", set_mask);
  LIBCE("sigprocmask", g_sigprocmask);
  LIBCE("sigaltstack", g_sigaltstack);
  LIBCE("sigemptyset", +[](uint64_t *s) { return (int) (*s = 0); });
  LIBCE("sigfillset", +[](uint64_t *s) { return *s = ~0ULL, 0; });
  LIBCE("sigaddset", +[](uint64_t *s, int n) { return bad_signal(n) ? (int) fail(EINVAL) : (*s |= sig_bit(n), 0); });
  LIBCE("sigdelset", +[](uint64_t *s, int n) { return bad_signal(n) ? (int) fail(EINVAL) : (*s &= ~sig_bit(n), 0); });
  LIBCE("sigismember", +[](const uint64_t *s, int n) { return bad_signal(n) ? (int) fail(EINVAL) : (int) (*s >> (n - 1) & 1); });
}

// ---- semaphores ----

// sem_t (16 bytes in the guest, 32 in glibc) is a count here; waiting is the futex's.
static int g_sem_init(std::atomic<int32_t> *s, int, unsigned n) {
  if (n > INT32_MAX) return (int) fail(EINVAL);
  s->store((int) n);
  return 0;
}
static int g_sem_trywait(std::atomic<int32_t> *s) {
  int32_t n = s->load();
  while (n > 0)
    if (s->compare_exchange_weak(n, n - 1)) return 0;
  return (int) fail(EAGAIN);
}
static int sem_wait_until(std::atomic<int32_t> *s, const struct timespec *end) {
  for (;;) {
    int32_t n = s->load();
    while (n > 0)
      if (s->compare_exchange_weak(n, n - 1)) return 0;
    if (run_signals()) return (int) fail(EINTR);
    struct timespec now, slice = {0, 10000000};  // at most 10 ms, to see signals
    if (end) {
      clock_gettime(CLOCK_REALTIME, &now);
      int64_t left = (int64_t) (end->tv_sec - now.tv_sec) * 1000000000 + (end->tv_nsec - now.tv_nsec);
      if (left <= 0) return (int) fail(ETIMEDOUT);
      if (left < slice.tv_nsec) slice.tv_nsec = left;
    }
    g_syscall(98, guest(s), 128, 0, guest(&slice));  // FUTEX_WAIT, while the count is 0
  }
}
static int g_sem_post(std::atomic<int32_t> *s) {
  if (s->fetch_add(1) == INT32_MAX) return s->fetch_sub(1), (int) fail(EOVERFLOW);
  g_syscall(98, guest(s), 129, 1, 0);  // FUTEX_WAKE
  return 0;
}

// ---- polling ----

static int poll_for(struct pollfd *p, uint64_t n, int64_t ms) {
  int r = 0;
  int w = wait_until(ms, [&] { return (r = poll(p, (nfds_t) n, 0)) != 0; });
  return w < 0 ? -1 : r;
}
// After an EAGAIN: false, with errno, if the descriptor is a non-blocking one or a signal came first.
static bool io_wait(int fd, short events) {
  int flags = fcntl(fd, F_GETFL);
  if (flags < 0) return false;
  if (flags & O_NONBLOCK) return errno = EAGAIN, false;
  struct pollfd p = {fd, events, 0};
  return poll_for(&p, 1, -1) >= 0;
}
static int64_t ms_of(const struct timespec *t) { return t ? (int64_t) t->tv_sec * 1000 + (t->tv_nsec + 999999) / 1000000 : -1; }

static int poll_guest(struct pollfd *p, uint64_t n, int64_t ms) {
  bool own = false;
  for (uint64_t i = 0; i < n; i++) own |= (unsigned) p[i].fd < 3;
  if (!own) return poll_for(p, n, ms);
  std::vector<struct pollfd> h(p, p + n);
  for (auto &x : h) x.fd = host_fd(x.fd);
  int r = poll_for(h.data(), n, ms);
  for (uint64_t i = 0; i < n; i++) p[i].revents = h[i].revents;
  return r;
}

struct MaskScope {  // ppoll and pselect wait under another signal mask
  Thread *t = thread();
  uint64_t old = t->sigmask;
  MaskScope(const uint64_t *m) {
    if (m) t->sigmask = *m;
  }
  ~MaskScope() { t->sigmask = old; }
};
// fd_set is 1024 bits on both sides.
static bool fd_in(const uint8_t *s, int fd) { return s && (s[fd / 8] >> (fd % 8) & 1); }
static int select_for(int n, uint8_t *rd, uint8_t *wr, uint8_t *ex, int64_t ms) {
  if (n < 0 || n > (int) A64_FD_SETSIZE) return (int) fail(EINVAL);
  std::vector<struct pollfd> p;
  std::vector<int> names;  // the guest's
  for (int fd = 0; fd < n; fd++) {
    short e = (fd_in(rd, fd) ? POLLIN : 0) | (fd_in(wr, fd) ? POLLOUT : 0) | (fd_in(ex, fd) ? POLLPRI : 0);
    if (e) p.push_back({host_fd(fd), e, 0}), names.push_back(fd);
  }
  int r = poll_for(p.data(), p.size(), ms);
  if (r < 0) return r;
  for (auto &x : p)
    if (x.revents & POLLNVAL) return (int) fail(EBADF);
  for (uint8_t *s : {rd, wr, ex})
    if (s) memset(s, 0, (n + 63) / 64 * 8);
  int count = 0;
  for (size_t i = 0; i < p.size(); i++) {
    auto &x = p[i];
    int fd = names[i];
    auto set = [&](uint8_t *s, int want, int got) {
      if ((x.events & want) && (x.revents & got)) s[fd / 8] |= 1 << (fd % 8), count++;
    };
    set(rd, POLLIN, POLLIN | POLLHUP | POLLERR);
    set(wr, POLLOUT, POLLOUT | POLLERR);
    set(ex, POLLPRI, POLLPRI);
  }
  return count;
}
static int g_select(int n, uint8_t *rd, uint8_t *wr, uint8_t *ex, int64_t *tv) {
  if (!tv) return select_for(n, rd, wr, ex, -1);
  int64_t ms = tv[0] * 1000 + (tv[1] + 999) / 1000, t0 = now_ms();
  int r = select_for(n, rd, wr, ex, ms);
  int64_t left = std::max<int64_t>(0, ms - (now_ms() - t0));  // Linux leaves what remained
  if (r >= 0) tv[0] = left / 1000, tv[1] = left % 1000 * 1000;
  return r;
}
static int sleep_for(int64_t ns, int64_t *rem) {
  int64_t ms = (ns + 999999) / 1000000, end = now_ms() + ms;
  if (wait_until(ms, [] { return false; }) == 0) return 0;
  int64_t left = std::max<int64_t>(0, end - now_ms());
  if (rem) rem[0] = left / 1000, rem[1] = left % 1000 * 1000000;
  return -1;
}
static int g_nanosleep_sig(const struct timespec *t, int64_t *rem) {
  if (t->tv_nsec < 0 || t->tv_nsec > 999999999 || t->tv_sec < 0) return (int) fail(EINVAL);
  if (t->tv_sec == 0 && t->tv_nsec < 2000000) {  // short ones exactly, by the host
    if (run_signals()) return (int) fail(EINTR);
    return g_nanosleep(t, rem);
  }
  return sleep_for((int64_t) t->tv_sec * 1000000000 + t->tv_nsec, rem);
}

static void init_polling() {
  LIBCE("sem_init", g_sem_init);
  LIBCE("sem_destroy", +[](void *) { return 0; });
  LIBCE("sem_wait", +[](std::atomic<int32_t> *s) { return sem_wait_until(s, nullptr); });
  LIBCE("sem_timedwait", sem_wait_until);
  LIBCE("sem_trywait", g_sem_trywait);
  LIBCE("sem_post", g_sem_post);
  LIBCE("sem_getvalue", +[](std::atomic<int32_t> *s, int *v) { return *v = s->load(), 0; });
  LIBCE("poll", +[](struct pollfd *p, uint32_t n, int ms) { return poll_guest(p, n, ms); });
  LIBCE("ppoll", +[](struct pollfd *p, uint32_t n, const struct timespec *t, const uint64_t *mask) {
    MaskScope m(mask);
    return poll_guest(p, n, ms_of(t));
  });
  LIBCE("select", g_select);
  LIBCE("pselect", +[](int n, uint8_t *r, uint8_t *w, uint8_t *e, const struct timespec *t, const uint64_t *mask) {
    MaskScope m(mask);
    return select_for(n, r, w, e, ms_of(t));
  });
  LIBCE("nanosleep", g_nanosleep_sig);
  LIBCE("sleep", +[](unsigned s) {
    int64_t rem[2] = {0, 0};
    return sleep_for((int64_t) s * 1000000000, rem) ? (unsigned) (rem[0] + (rem[1] > 0)) : 0u;
  });
  LIBC("__FD_SET_chk", +[](int fd, uint8_t *s, uint64_t n) { check_size(fd / 8 + 1, n, "FD_SET"), s[fd / 8] |= 1 << (fd % 8); });
  LIBC("__FD_CLR_chk", +[](int fd, uint8_t *s, uint64_t n) { check_size(fd / 8 + 1, n, "FD_CLR"), s[fd / 8] &= ~(1 << (fd % 8)); });
  LIBC("__FD_ISSET_chk", +[](int fd, const uint8_t *s, uint64_t n) { return check_size(fd / 8 + 1, n, "FD_ISSET"), (int) fd_in(s, fd); });
}

// ---- mappings ----
//
// A mapping is a block of the heap: neither host maps at a chosen address, and wasm has no page protection.
// Parts can be unmapped (an allocator trims a block to its alignment); the block is freed with its last page.
// A private mapping of a file is a copy of it; a shared one is kept like the file (shared_files.inc).

struct Mapping {
  uint64_t size;
  std::vector<bool> gone;  // unmapped pages
  uint64_t left;
  bool file;
};
LASTING static std::map<uint64_t, Mapping> maps;
LASTING static std::mutex map_lock;
static const uint64_t MAP_PAGE = 4096;
static uint64_t map_align() { return std::max<uint64_t>((uint64_t) sysconf(_SC_PAGESIZE), 16384); }

static std::map<uint64_t, Mapping>::iterator map_of(uint64_t p, uint64_t n) {  // holding map_lock
  auto it = maps.upper_bound(p);
  if (it == maps.begin()) return maps.end();
  --it;
  return p >= it->first && p + n <= it->first + it->second.size ? it : maps.end();
}
static uint64_t g_mmap(uint64_t want, uint64_t n, int prot, int flags, int fd, int64_t off) {
  const uint64_t failed = ~0ULL;
  if (!n || (off & (MAP_PAGE - 1))) return fail(EINVAL), failed;
  bool file = !(flags & A64_MAP_ANONYMOUS);
  if (file && (flags & A64_MAP_SHARED)) {
    if (flags & A64_MAP_FIXED) return fail(ENODEV), failed;
    uint8_t *p = shared_map((n + MAP_PAGE - 1) & ~(MAP_PAGE - 1), prot & A64_PROT_WRITE, fd, (uint64_t) off);
    return p ? guest(p) : failed;
  }
  n = (n + MAP_PAGE - 1) & ~(MAP_PAGE - 1);
  uint8_t *p;
  if (flags & A64_MAP_FIXED) {  // only over a part of an earlier one
    std::lock_guard<std::mutex> g(map_lock);
    auto it = map_of(want, n);
    if (it == maps.end() || (want & (MAP_PAGE - 1))) return fail(ENOMEM), failed;
    for (uint64_t k = (want - it->first) / MAP_PAGE, e = k + n / MAP_PAGE; k < e; k++)
      if (it->second.gone[k]) it->second.gone[k] = false, it->second.left++;
    p = (uint8_t *) (uintptr_t) want;
  } else {
    if (too_big(n + map_align())) return failed;
    uint64_t size = (n + map_align() - 1) & ~(map_align() - 1);
    p = (uint8_t *) aligned_alloc((size_t) map_align(), (size_t) size);
    if (!p) return fail(ENOMEM), failed;
    std::lock_guard<std::mutex> g(map_lock);
    maps[guest(p)] = {n, std::vector<bool>(n / MAP_PAGE), n / MAP_PAGE, file};
  }
  memset(p, 0, n);
  if (file) {
    for (uint64_t done = 0; done < n;) {
      ssize_t r = pread(fd, p + done, (size_t) (n - done), off + (int64_t) done);
      if (r == 0) break;
      if (r > 0) {
        done += r;
        continue;
      }
      int e = errno;
      if (e == EINTR) continue;
      if (!(flags & A64_MAP_FIXED)) {
        std::lock_guard<std::mutex> g(map_lock);
        maps.erase(guest(p));
        free(p);
      }
      return fail(e), failed;
    }
    errno = 0;
  }
  return guest(p);
}
static int g_munmap(uint64_t p, uint64_t n) {
  if (!n || (p & (MAP_PAGE - 1))) return (int) fail(EINVAL);
  n = (n + MAP_PAGE - 1) & ~(MAP_PAGE - 1);
  if (shared_unmap(p, n)) return 0;
  if (self) drop_contexts(self, p, p + n - 1);
  std::lock_guard<std::mutex> g(map_lock);
  auto it = map_of(p, n);
  if (it == maps.end()) {
    // Linux accepts a range with nothing mapped in it; one that only overlaps a mapping is not supported.
    auto next = maps.lower_bound(p);
    if (map_of(p, 1) != maps.end() || (next != maps.end() && next->first < p + n)) return (int) fail(EINVAL);
    return 0;
  }
  Mapping &m = it->second;
  for (uint64_t k = (p - it->first) / MAP_PAGE, e = k + n / MAP_PAGE; k < e; k++)
    if (!m.gone[k]) m.gone[k] = true, m.left--;
  if (!m.left) {
    free((void *) (uintptr_t) it->first);
    maps.erase(it);
  }
  return 0;
}
static uint64_t g_mremap(uint64_t p, uint64_t from, uint64_t to, int flags) {
  const uint64_t failed = ~0ULL;
  if ((p & (MAP_PAGE - 1)) || !from || !to || (flags & ~1)) return fail(EINVAL), failed;  // 1: MREMAP_MAYMOVE
  from = (from + MAP_PAGE - 1) & ~(MAP_PAGE - 1), to = (to + MAP_PAGE - 1) & ~(MAP_PAGE - 1);
  if (shared_at(p, from, [](auto) {})) {  // a larger one: the caller can map the file again
    if (to > from) return fail(ENOMEM), failed;
  } else {
    std::lock_guard<std::mutex> g(map_lock);
    auto it = map_of(p, from);
    if (it == maps.end()) return fail(EFAULT), failed;
    for (uint64_t k = (p - it->first) / MAP_PAGE, e = k + from / MAP_PAGE; k < e; k++)
      if (it->second.gone[k]) return fail(EFAULT), failed;
    // A larger view of a file would need the file, which may be closed by now.
    if (to > from && (it->second.file || !(flags & 1))) return fail(ENOMEM), failed;
  }
  if (to == from) return p;
  if (to < from) return g_munmap(p + to, from - to) ? failed : p;
  uint64_t q = g_mmap(0, to, A64_PROT_READ | A64_PROT_WRITE, A64_MAP_PRIVATE | A64_MAP_ANONYMOUS, -1, 0);
  if (q == failed) return failed;
  memcpy((void *) (uintptr_t) q, (void *) (uintptr_t) p, from);
  g_munmap(p, from);
  return q;
}
static int g_madvise(uint64_t p, uint64_t n, int advice) {
  if (p & (MAP_PAGE - 1)) return (int) fail(EINVAL);
  // Contents given up: how a library lets go of a finished coroutine's stack.
  if (self && n && (advice == A64_MADV_DONTNEED || advice == 8 /* MADV_FREE */)) drop_contexts(self, p, p + n - 1);
  if (advice == A64_MADV_DONTNEED && !shared_at(p, 1, [](auto) {})) {  // anonymous pages read zero afterwards
    n = (n + MAP_PAGE - 1) & ~(MAP_PAGE - 1);
    std::lock_guard<std::mutex> g(map_lock);
    auto it = map_of(p, n);
    if (it == maps.end()) return (int) fail(ENOMEM);
    if (!it->second.file) memset((void *) (uintptr_t) p, 0, n);
  }
  return 0;
}

static void init_mappings() {
  LIBCE("mmap", g_mmap);
  LIBCE("mmap64", g_mmap);
  LIBCE("munmap", g_munmap);
  LIBCE("mremap", g_mremap);
  LIBCE("madvise", g_madvise);
  LIBCE("mprotect", +[](uint64_t p, uint64_t, int prot) {
    if (p & (MAP_PAGE - 1)) return (int) fail(EINVAL);
    int r = 0;
    if (prot & A64_PROT_WRITE)
      shared_at(p, 1, [&](auto s) {
        if ((fcntl(s->fd, F_GETFL) & O_ACCMODE) == O_RDWR) s->writable = true;
        else r = (int) fail(EACCES);
      });
    return r;
  });
  LIBCE("msync", +[](uint64_t p, uint64_t, int) {
    shared_at(p, 1, [](auto s) { shared_store(*s); });
    return 0;
  });
  LIBCE("mlock", +[](uint64_t, uint64_t) { return 0; });
  LIBCE("munlock", +[](uint64_t, uint64_t) { return 0; });
  LIBC("malloc_usable_size", +[](void *p) { return (uint64_t) (p ? malloc_usable_size(p) : 0); });
}

// ---- sockets ----

// Sockets are Emscripten's in wasm: what they can reach is the page's matter. Addresses are laid out alike.
static const ErrnoPair sockopts[] = {{SO_RCVTIMEO, A64_SO_RCVTIMEO}, {SO_SNDTIMEO, A64_SO_SNDTIMEO}};
static int sockopt(int level, int name) {
  if (level == SOL_SOCKET)
    for (auto &p : sockopts)
      if (p.guest == name) return p.host;
  return name;
}

struct GuestMsg {
  uint64_t name;
  uint32_t namelen;
  uint64_t iov, iovlen, control, controllen;
  int32_t flags;
};
static_assert(sizeof(GuestMsg) == A64_SIZEOF_STRUCT_MSGHDR && offsetof(GuestMsg, flags) == A64_OFF_msghdr_msg_flags);
static const uint64_t CHDR = A64_SIZEOF_STRUCT_CMSGHDR;  // {size_t len; int level, type;}

static std::vector<struct iovec> iov_in(uint64_t iov, uint64_t n) {
  std::vector<struct iovec> v(n);
  for (uint64_t i = 0; i < n; i++) v[i] = {(void *) (uintptr_t) at(iov, 16 * i), (size_t) at(iov, 16 * i + 8)};
  return v;
}
static int64_t g_sendmsg(int fd, const GuestMsg *g, int flags) {
  auto iov = iov_in(g->iov, g->iovlen);
  std::vector<uint8_t> control;
  for (uint64_t o = 0; g->control && o + CHDR <= g->controllen;) {
    uint64_t c = g->control + o, len = at(c);
    if (len < CHDR || o + len > g->controllen) return fail(EINVAL);
    size_t data = (size_t) (len - CHDR), old = control.size();
    control.resize(old + CMSG_SPACE(data));
    auto *h = (struct cmsghdr *) (control.data() + old);
    h->cmsg_len = CMSG_LEN(data);
    memcpy(&h->cmsg_level, (void *) (uintptr_t) (c + 8), 4);
    memcpy(&h->cmsg_type, (void *) (uintptr_t) (c + 12), 4);
    memcpy(CMSG_DATA(h), (void *) (uintptr_t) (c + CHDR), data);
    o += (len + 7) & ~7ULL;
  }
  struct msghdr h = {};
  h.msg_name = (void *) (uintptr_t) g->name, h.msg_namelen = g->namelen;
  h.msg_iov = iov.data(), h.msg_iovlen = iov.size();
  h.msg_control = control.empty() ? nullptr : control.data(), h.msg_controllen = control.size();
  return sendmsg(fd, &h, flags);
}
static int64_t g_recvmsg(int fd, GuestMsg *g, int flags) {
  auto iov = iov_in(g->iov, g->iovlen);
  std::vector<uint8_t> control(g->control ? (size_t) g->controllen : 0);
  struct msghdr h = {};
  h.msg_name = (void *) (uintptr_t) g->name, h.msg_namelen = g->namelen;
  h.msg_iov = iov.data(), h.msg_iovlen = iov.size();
  h.msg_control = control.empty() ? nullptr : control.data(), h.msg_controllen = control.size();
  ssize_t r = recvmsg(fd, &h, flags);
  if (r < 0) return -1;
  g->namelen = h.msg_namelen, g->flags = h.msg_flags;
  uint64_t o = 0;
  for (auto *c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c)) {
    uint64_t data = c->cmsg_len - CMSG_LEN(0), to = g->control + o;
    if (o + CHDR + data > g->controllen) {
      g->flags |= MSG_CTRUNC;
      break;
    }
    at(to) = CHDR + data;
    memcpy((void *) (uintptr_t) (to + 8), &c->cmsg_level, 4);
    memcpy((void *) (uintptr_t) (to + 12), &c->cmsg_type, 4);
    memcpy((void *) (uintptr_t) (to + CHDR), CMSG_DATA(c), (size_t) data);
    o = std::min<uint64_t>(g->controllen, o + ((CHDR + data + 7) & ~7ULL));
  }
  g->controllen = o;
  return r;
}
static uint64_t g_cmsg_next(const GuestMsg *m, uint64_t c) {
  uint64_t next = c + ((at(c) + 7) & ~7ULL), end = m->control + m->controllen;
  return next + CHDR > end || next + ((at(next) + 7) & ~7ULL) > end ? 0 : next;
}

static const ErrnoPair ai_flags[] = {
    {AI_PASSIVE, A64_AI_PASSIVE},         {AI_CANONNAME, A64_AI_CANONNAME}, {AI_NUMERICHOST, A64_AI_NUMERICHOST},
    {AI_NUMERICSERV, A64_AI_NUMERICSERV}, {AI_V4MAPPED, A64_AI_V4MAPPED},   {AI_ALL, A64_AI_ALL},
    {AI_ADDRCONFIG, A64_AI_ADDRCONFIG},
};
static const ErrnoPair ni_flags[] = {
    {NI_NOFQDN, A64_NI_NOFQDN},           {NI_NUMERICHOST, A64_NI_NUMERICHOST}, {NI_NAMEREQD, A64_NI_NAMEREQD},
    {NI_NUMERICSERV, A64_NI_NUMERICSERV}, {NI_DGRAM, A64_NI_DGRAM},
};
template <size_t N>
static int bits_to_host(const ErrnoPair (&t)[N], int g) {
  int h = 0;
  for (auto &p : t)
    if (g & p.guest) h |= p.host;
  return h;
}
static int eai_to_guest(int h) {
  switch (h) {
    case 0: return 0;
    case EAI_AGAIN: return A64_EAI_AGAIN;
    case EAI_BADFLAGS: return A64_EAI_BADFLAGS;
    case EAI_FAMILY: return A64_EAI_FAMILY;
    case EAI_MEMORY: return A64_EAI_MEMORY;
    case EAI_NONAME: return A64_EAI_NONAME;
    case EAI_SERVICE: return A64_EAI_SERVICE;
    case EAI_SOCKTYPE: return A64_EAI_SOCKTYPE;
    case EAI_SYSTEM: return A64_EAI_SYSTEM;
    case EAI_OVERFLOW: return A64_EAI_OVERFLOW;
    default: return A64_EAI_FAIL;
  }
}
static const char *g_gai_strerror(int e) {
  static const char *const text[] = {"Success", "Address family for hostname not supported", "Temporary failure in name resolution",
      "Invalid value for ai_flags", "Non-recoverable failure in name resolution", "ai_family not supported",
      "Memory allocation failure", "No address associated with hostname", "hostname nor servname provided, or not known",
      "servname not supported for ai_socktype", "ai_socktype not supported", "System error returned in errno",
      "Invalid value for hints", "Resolved protocol is unknown", "Argument buffer overflow"};
  return e >= 0 && e < 15 ? text[e] : "Unknown error";
}
struct GuestAddrinfo {
  int32_t flags, family, socktype, protocol;
  uint32_t addrlen;
  uint64_t canonname, addr, next;
  struct sockaddr_storage storage;  // beyond the guest's structure
};
static_assert(offsetof(GuestAddrinfo, storage) == A64_SIZEOF_STRUCT_ADDRINFO && offsetof(GuestAddrinfo, addr) == A64_OFF_addrinfo_ai_addr);
static void g_freeaddrinfo(GuestAddrinfo *a) {
  while (a) {
    auto *next = (GuestAddrinfo *) (uintptr_t) a->next;
    free((void *) (uintptr_t) a->canonname);
    free(a);
    a = next;
  }
}
static int g_getaddrinfo(const char *host, const char *service, const GuestAddrinfo *hint, uint64_t *out) {
  struct addrinfo h = {}, *found = nullptr;
  if (hint) {
    h.ai_flags = bits_to_host(ai_flags, hint->flags);
    h.ai_family = hint->family, h.ai_socktype = hint->socktype, h.ai_protocol = hint->protocol;
  }
  if (int e = getaddrinfo(host, service, hint ? &h : nullptr, &found)) return eai_to_guest(e);
  uint64_t first = 0, *link = &first;
  for (auto *a = found; a; a = a->ai_next) {
    auto *g = (GuestAddrinfo *) calloc(1, sizeof(GuestAddrinfo));
    g->flags = hint ? hint->flags : 0;
    g->family = a->ai_family, g->socktype = a->ai_socktype, g->protocol = a->ai_protocol;
    g->addrlen = a->ai_addrlen;
    memcpy(&g->storage, a->ai_addr, std::min<size_t>(a->ai_addrlen, sizeof(g->storage)));
    g->addr = guest(&g->storage);
    if (a->ai_canonname) g->canonname = guest(strdup(a->ai_canonname));
    *link = guest(g), link = &g->next;
  }
  freeaddrinfo(found);
  *out = first;
  return 0;
}
static int g_getnameinfo(const struct sockaddr *a, uint32_t n, char *host, uint64_t hn, char *serv, uint64_t sn, int flags) {
  return eai_to_guest(getnameinfo(a, n, host, (socklen_t) hn, serv, (socklen_t) sn, bits_to_host(ni_flags, flags)));
}

// Databases with static results: one per thread, as in bionic.
struct HostEnt {
  uint64_t name, aliases;
  int32_t type, length;
  uint64_t list;
  uint64_t none, addrs[9];
  char text[256];
  uint8_t bytes[8][16];
};
static thread_local HostEnt hostent;
static HostEnt *hostent_start(const char *name, int type) {
  HostEnt &h = hostent;
  h = HostEnt();
  snprintf(h.text, sizeof h.text, "%s", name);
  h.name = guest(h.text), h.aliases = guest(&h.none), h.list = guest(h.addrs);
  h.type = type, h.length = type == AF_INET ? 4 : 16;
  return &h;
}
static HostEnt *g_gethostbyname(const char *name) {
  struct addrinfo hint = {}, *found = nullptr;
  hint.ai_family = AF_INET, hint.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(name, nullptr, &hint, &found)) return nullptr;
  HostEnt *h = hostent_start(name, AF_INET);
  int n = 0;
  for (auto *a = found; a && n < 8; a = a->ai_next, n++) {
    memcpy(h->bytes[n], &((struct sockaddr_in *) a->ai_addr)->sin_addr, 4);
    h->addrs[n] = guest(h->bytes[n]);
  }
  freeaddrinfo(found);
  return h;
}
static HostEnt *g_gethostbyaddr(const void *addr, uint32_t len, int type) {
  struct sockaddr_storage s = {};
  if (type == AF_INET && len >= 4) memcpy(&((struct sockaddr_in *) &s)->sin_addr, addr, 4);
  else if (type == AF_INET6 && len >= 16) memcpy(&((struct sockaddr_in6 *) &s)->sin6_addr, addr, 16);
  else return nullptr;
  s.ss_family = type;
  char name[256];
  if (getnameinfo((struct sockaddr *) &s, type == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6), name, sizeof name,
                  nullptr, 0, NI_NAMEREQD))
    return nullptr;
  HostEnt *h = hostent_start(name, type);
  memcpy(h->bytes[0], addr, h->length);
  h->addrs[0] = guest(h->bytes[0]);
  return h;
}
struct ServEnt {
  uint64_t name, aliases;
  int32_t port;
  uint64_t proto, none;
};
static ServEnt *serv_find(const char *name, int port, const char *proto) {
  static const struct {
    const char *name;
    int port;
    const char *proto;
  } table[] = {{"echo", 7, "tcp"}, {"ftp", 21, "tcp"}, {"ssh", 22, "tcp"}, {"telnet", 23, "tcp"}, {"smtp", 25, "tcp"},
               {"domain", 53, "tcp"}, {"domain", 53, "udp"}, {"http", 80, "tcp"}, {"pop3", 110, "tcp"}, {"ntp", 123, "udp"},
               {"imap2", 143, "tcp"}, {"https", 443, "tcp"}, {"imaps", 993, "tcp"}, {"pop3s", 995, "tcp"}};
  static thread_local ServEnt s;
  for (auto &e : table)
    if ((name ? !strcmp(name, e.name) : htons(e.port) == (uint16_t) port) && (!proto || !strcmp(proto, e.proto))) {
      s.name = guest(e.name), s.aliases = guest(&s.none), s.none = 0;
      s.port = htons(e.port), s.proto = guest(e.proto);
      return &s;
    }
  return nullptr;
}
// The one interface every process has.
static int g_getifaddrs(uint64_t *out) {
  struct Node {
    uint64_t next, name;
    uint32_t flags;
    uint64_t addr, mask, dest, data;
    struct sockaddr_in a, m;
  };
  static_assert(offsetof(Node, a) == A64_SIZEOF_STRUCT_IFADDRS && offsetof(Node, addr) == A64_OFF_ifaddrs_ifa_addr);
  auto *n = (Node *) calloc(1, sizeof(Node));
  n->name = guest("lo"), n->flags = 0x49;  // UP | LOOPBACK | RUNNING
  n->a.sin_family = n->m.sin_family = AF_INET;
  n->a.sin_addr.s_addr = htonl(INADDR_LOOPBACK), n->m.sin_addr.s_addr = htonl(0xff000000);
  n->addr = guest(&n->a), n->mask = guest(&n->m);
  *out = guest(n);
  return 0;
}

// The socket calls on an end of a socketpair, which in wasm is no socket of Emscripten's (rt/sockets.js): tried once
// the host has refused the descriptor.
#ifdef __EMSCRIPTEN__
extern "C" void ecv_socketpair(int *fds, int nonblock);
extern "C" int ecv_pair_end(int fd, int how);
static bool pair_end(int64_t r, int fd, int how = 0) {
  if (r >= 0) return false;
  int e = errno;
  bool is = (e == EBADF || e == ENOTSOCK) && ecv_pair_end(fd, how);
  errno = e;
  return is;
}
static int g_socketpair(int domain, int type, int protocol, int *fds) {
  if (domain != AF_UNIX) return (int) fail(EAFNOSUPPORT);
  if ((type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) != SOCK_STREAM || protocol) return (int) fail(EPROTONOSUPPORT);
  ecv_socketpair(fds, !!(type & SOCK_NONBLOCK));
  return 0;
}
static ssize_t pair_io(int fd, void *b, size_t n, int flags, bool out) {
  if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL)) return fail(EOPNOTSUPP);
  if (!(flags & MSG_DONTWAIT)) return out ? io_write(fd, b, n) : io_read(fd, b, n);
  if (!out) return read(fd, b, n);  // (never blocks)
  struct pollfd p = {fd, POLLOUT, 0};
  if (poll(&p, 1, 0) <= 0) return fail(EAGAIN);
  return write(fd, b, n);
}
static int pair_name(struct sockaddr *a, socklen_t *n) {
  sa_family_t f = AF_UNIX;
  memcpy(a, &f, std::min<size_t>(*n, sizeof f));
  *n = sizeof f;
  return 0;
}
static int pair_option(int l, int o, void *v, socklen_t *n) {
  if (l != SOL_SOCKET || *n < 4) return (int) fail(EINVAL);
  *(int *) v = o == A64_SO_TYPE ? SOCK_STREAM : o == A64_SO_SNDBUF || o == A64_SO_RCVBUF ? 65536 : 0;
  *n = 4;
  return 0;
}
#define PAIR(call, fd, other) ({ auto r_ = call; pair_end(r_, fd) ? (decltype(r_)) (other) : r_; })
#else
static int g_socketpair(int domain, int type, int protocol, int *fds) { return socketpair(domain, type, protocol, fds); }
#define PAIR(call, fd, other) (call)
#endif
static int g_shutdown(int fd, int how) {
  int r = shutdown(fd, how);
#ifdef __EMSCRIPTEN__
  if (pair_end(r, fd, how == SHUT_RD ? 1 : how == SHUT_WR ? 2 : 3)) return 0;
#endif
  return r;
}

static void init_sockets() {
  LIBCE("socket", (int (*)(int, int, int)) socket);
  LIBCE("socketpair", g_socketpair);
  LIBCE("bind", +[](int s, const struct sockaddr *a, uint32_t n) { return bind(s, a, n); });
  LIBCE("connect", +[](int s, const struct sockaddr *a, uint32_t n) { return connect(s, a, n); });
  LIBCE("listen", (int (*)(int, int)) listen);
  LIBCE("accept", +[](int s, struct sockaddr *a, socklen_t *n) { return accept(s, a, n); });
  LIBCE("accept4", +[](int s, struct sockaddr *a, socklen_t *n, int f) { return accept4(s, a, n, f); });
  LIBCE("getsockname", +[](int s, struct sockaddr *a, socklen_t *n) { return PAIR(getsockname(s, a, n), s, pair_name(a, n)); });
  LIBCE("getpeername", +[](int s, struct sockaddr *a, socklen_t *n) { return PAIR(getpeername(s, a, n), s, pair_name(a, n)); });
  LIBCE("shutdown", g_shutdown);
  LIBCE("setsockopt", +[](int s, int l, int o, const void *v, uint32_t n) { return PAIR(setsockopt(s, l, sockopt(l, o), v, n), s, 0); });
  LIBCE("getsockopt", +[](int s, int l, int o, void *v, socklen_t *n) {
    int r = PAIR(getsockopt(s, l, sockopt(l, o), v, n), s, pair_option(l, o, v, n));
    if (!r && l == SOL_SOCKET && o == A64_SO_ERROR) *(int *) v = errno_to_guest(*(int *) v);
    return r;
  });
  LIBCE("send", +[](int s, const void *b, size_t n, int f) { return PAIR(send(s, b, n, f), s, pair_io(s, (void *) b, n, f, true)); });
  LIBCE("recv", +[](int s, void *b, size_t n, int f) { return PAIR(recv(s, b, n, f), s, pair_io(s, b, n, f, false)); });
  LIBCE("sendto", +[](int s, const void *b, size_t n, int f, const struct sockaddr *a, uint32_t an) { return PAIR(sendto(s, b, n, f, a, an), s, pair_io(s, (void *) b, n, f, true)); });
  LIBCE("recvfrom", +[](int s, void *b, size_t n, int f, struct sockaddr *a, socklen_t *an) { return PAIR(recvfrom(s, b, n, f, a, an), s, pair_io(s, b, n, f, false)); });
  LIBCE("sendmsg", g_sendmsg);
  LIBCE("recvmsg", g_recvmsg);
  LIBC("__cmsg_nxthdr", g_cmsg_next);
  LIBCE("getaddrinfo", g_getaddrinfo);
  LIBC("freeaddrinfo", g_freeaddrinfo);
  LIBCE("getnameinfo", g_getnameinfo);
  LIBC("gai_strerror", g_gai_strerror);
  LIBCE("gethostbyname", g_gethostbyname);
  LIBCE("gethostbyaddr", g_gethostbyaddr);
  LIBC("getservbyname", +[](const char *n, const char *p) { return serv_find(n, 0, p); });
  LIBC("getservbyport", +[](int port, const char *p) { return serv_find(nullptr, port, p); });
  LIBCE("inet_ntop", +[](int f, const void *a, char *d, uint32_t n) { return inet_ntop(f, a, d, n); });
  LIBCE("inet_pton", (int (*)(int, const char *, void *)) inet_pton);
  LIBC("inet_ntoa", +[](uint32_t a) {  // struct in_addr, by value
    static thread_local char text[16];
    return inet_ntop(AF_INET, &a, text, sizeof text);
  });
  LIBC("inet_addr", +[](const char *s) { return (uint32_t) inet_addr(s); });
  LIBC("inet_aton", +[](const char *s, struct in_addr *a) { return inet_aton(s, a); });
  LIBCE("getifaddrs", g_getifaddrs);
  LIBC("freeifaddrs", (void (*)(void *)) free);
  LIBCE("if_nametoindex", +[](const char *n) { return strcmp(n, "lo") ? (fail(ENODEV), 0u) : 1u; });
  LIBCE("if_indextoname", +[](unsigned i, char *n) { return i == 1 ? strcpy(n, "lo") : (fail(ENXIO), nullptr); });
  LIBCE("gethostname", +[](char *d, uint64_t n) { return n < 10 ? (int) fail(ENAMETOOLONG) : (strcpy(d, "localhost"), 0); });
}

// ---- users ----

// bionic has no user file: names are made from ids (u0_a123 is the first user's app 10123).
struct Passwd {
  uint64_t name, passwd;
  uint32_t uid, gid;
  uint64_t gecos, dir, shell;
};
struct Group {
  uint64_t name, passwd;
  uint32_t gid;
  uint64_t mem;
};
static_assert(sizeof(Passwd) == A64_SIZEOF_STRUCT_PASSWD && sizeof(Group) == A64_SIZEOF_STRUCT_GROUP);
static const std::pair<const char *, uint32_t> android_ids[] = {{"root", 0}, {"system", 1000}, {"shell", 2000}, {"nobody", 9999}};
static bool id_name(uint32_t id, char *out, size_t n) {
  for (auto &a : android_ids)
    if (a.second == id) return snprintf(out, n, "%s", a.first), true;
  uint32_t app = id % 100000;
  if (app >= 10000 && app <= 19999) return snprintf(out, n, "u%u_a%u", id / 100000, app - 10000), true;
  return false;
}
static bool name_id(const char *name, uint32_t *id) {
  for (auto &a : android_ids)
    if (!strcmp(a.first, name)) return *id = a.second, true;
  unsigned user, app;
  int end = 0;
  if (sscanf(name, "u%u_a%u%n", &user, &app, &end) != 2 || name[end] || app > 9999) return false;
  return *id = user * 100000 + 10000 + app, true;
}
static int passwd_fill(uint32_t uid, Passwd *p, char *buf, uint64_t n) {  // 0, or errno
  char name[32];
  if (!id_name(uid, name, sizeof name)) return ENOENT;
  if (n < strlen(name) + 1) return ERANGE;
  strcpy(buf, name);
  *p = {guest(buf), 0, uid, uid, 0, guest(uid % 100000 >= 10000 ? "/data" : "/"), guest("/bin/sh")};
  return 0;
}
static int group_fill(uint32_t gid, Group *g, char *buf, uint64_t n) {  // the name, then {name, NULL}
  char name[32];
  if (!id_name(gid, name, sizeof name)) return ENOENT;
  uint64_t members = (guest(buf) + strlen(name) + 1 + 7) & ~7ULL;
  if (members + 16 > guest(buf) + n) return ERANGE;
  strcpy(buf, name);
  at(members) = guest(buf), at(members, 8) = 0;
  *g = {guest(buf), 0, gid, members};
  return 0;
}
static thread_local Passwd own_passwd;
static thread_local Group own_group;
static thread_local uint64_t own_name[2][8];
static Passwd *passwd_of(uint32_t uid) {
  int e = passwd_fill(uid, &own_passwd, (char *) own_name[0], 64);
  return e ? (fail(e), nullptr) : &own_passwd;
}
static Group *group_of(uint32_t gid) {
  int e = group_fill(gid, &own_group, (char *) own_name[1], 64);
  return e ? (fail(e), nullptr) : &own_group;
}
// The _r functions return an errno value; "no such entry" is 0 with a null result.
static int found_r(int e, uint64_t p, uint64_t *result) { return *result = e ? 0 : p, e == ENOENT ? 0 : e; }

static void init_users() {
  LIBCE("getpwuid", passwd_of);
  LIBCE("getpwnam", +[](const char *n) {
    uint32_t id;
    return name_id(n, &id) ? passwd_of(id) : (fail(ENOENT), nullptr);
  });
  LIBCP("getpwuid_r", +[](uint32_t id, Passwd *p, char *b, uint64_t n, uint64_t *r) { return found_r(passwd_fill(id, p, b, n), guest(p), r); });
  LIBCP("getpwnam_r", +[](const char *name, Passwd *p, char *b, uint64_t n, uint64_t *r) {
    uint32_t id;
    return found_r(name_id(name, &id) ? passwd_fill(id, p, b, n) : ENOENT, guest(p), r);
  });
  LIBCE("getgrgid", group_of);
  LIBCE("getgrnam", +[](const char *n) {
    uint32_t id;
    return name_id(n, &id) ? group_of(id) : (fail(ENOENT), nullptr);
  });
  LIBCP("getgrnam_r", +[](const char *name, Group *g, char *b, uint64_t n, uint64_t *r) {
    uint32_t id;
    return found_r(name_id(name, &id) ? group_fill(id, g, b, n) : ENOENT, guest(g), r);
  });
  LIBC("getlogin", +[]() { return id_name(getuid(), (char *) own_name[0], 64) ? (char *) own_name[0] : nullptr; });
  // Enumeration: no entries.
  LIBC("getpwent", +[]() { return (uint64_t) 0; });
  LIBC("setpwent", +[]() {});
  LIBC("endpwent", +[]() {});
  LIBC("getgrent", +[]() { return (uint64_t) 0; });
  LIBC("setgrent", +[]() {});
  LIBC("endgrent", +[]() {});
  LIBC("getuid", (uid_t(*)()) getuid);
  LIBC("geteuid", (uid_t(*)()) geteuid);
  LIBC("getgid", (gid_t(*)()) getgid);
  LIBC("getegid", (gid_t(*)()) getegid);
  LIBCE("getgroups", +[](int n, gid_t *g) { return n < 0 ? (int) fail(EINVAL) : n ? (*g = getgid(), 1) : 1; });
  LIBCE("getresuid", +[](uid_t *r, uid_t *e, uid_t *s) { return *r = *e = *s = getuid(), 0; });
  LIBCE("getresgid", +[](gid_t *r, gid_t *e, gid_t *s) { return *r = *e = *s = getgid(), 0; });
  // An app can only "change" to what it is (-1: leave it).
#define OWN(id, own) (id == (uint32_t) -1 || id == own())
  LIBCE("setuid", +[](uint32_t u) { return u == getuid() ? 0 : (int) fail(EPERM); });
  LIBCE("seteuid", +[](uint32_t u) { return u == getuid() ? 0 : (int) fail(EPERM); });
  LIBCE("setgid", +[](uint32_t g) { return g == getgid() ? 0 : (int) fail(EPERM); });
  LIBCE("setegid", +[](uint32_t g) { return g == getgid() ? 0 : (int) fail(EPERM); });
  LIBCE("setreuid", +[](uint32_t r, uint32_t e) { return OWN(r, getuid) && OWN(e, getuid) ? 0 : (int) fail(EPERM); });
  LIBCE("setregid", +[](uint32_t r, uint32_t e) { return OWN(r, getgid) && OWN(e, getgid) ? 0 : (int) fail(EPERM); });
  LIBCE("setresuid", +[](uint32_t r, uint32_t e, uint32_t s) { return OWN(r, getuid) && OWN(e, getuid) && OWN(s, getuid) ? 0 : (int) fail(EPERM); });
  LIBCE("setresgid", +[](uint32_t r, uint32_t e, uint32_t s) { return OWN(r, getgid) && OWN(e, getgid) && OWN(s, getgid) ? 0 : (int) fail(EPERM); });
#undef OWN
  LIBCE("setgroups", +[](uint64_t, const void *) { return (int) fail(EPERM); });
  LIBCE("initgroups", +[](const char *, uint32_t) { return (int) fail(EPERM); });
}

// ---- processes ----

// environ: the guest's copy, made again whenever the guest changes a variable. Its strings stay valid.
static uint64_t guest_environ;
extern "C" char **environ;
static void environ_changed() {
  LASTING static std::mutex m;
  LASTING static std::set<std::string> strings;
  std::lock_guard<std::mutex> g(m);
  size_t n = 0;
  while (environ && environ[n]) n++;
  auto *v = new uint64_t[n + 1];  // the old array is left to whoever still reads it
  for (size_t i = 0; i < n; i++) v[i] = guest(strings.insert(environ[i]).first->c_str());
  v[n] = 0;
  guest_environ = guest(v);
}

static int g_getrusage(int who, int64_t *g) {
#ifdef __EMSCRIPTEN__  // it has only stubs of these two
  if (who != A64_RUSAGE_SELF && who != A64_RUSAGE_CHILDREN) return (int) fail(EINVAL);
  memset(g, 0, A64_SIZEOF_STRUCT_RUSAGE);
  struct timespec t = {};
  if (who == A64_RUSAGE_SELF) clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
  g[0] = t.tv_sec, g[1] = t.tv_nsec / 1000;
  return 0;
#else
  struct rusage r;
  if (getrusage(who, &r)) return -1;
  int64_t v[] = {r.ru_utime.tv_sec, r.ru_utime.tv_usec, r.ru_stime.tv_sec, r.ru_stime.tv_usec, r.ru_maxrss, r.ru_ixrss,
                 r.ru_idrss, r.ru_isrss, r.ru_minflt, r.ru_majflt, r.ru_nswap, r.ru_inblock, r.ru_oublock, r.ru_msgsnd,
                 r.ru_msgrcv, r.ru_nsignals, r.ru_nvcsw, r.ru_nivcsw};
  static_assert(sizeof v == A64_SIZEOF_STRUCT_RUSAGE);
  memcpy(g, v, sizeof v);
  return 0;
#endif
}
static int g_getrlimit(int what, uint64_t *g) {  // rlim_t is 8 bytes on both sides, the resources' numbers Linux's
#ifdef __EMSCRIPTEN__
  if (what < 0 || what > 15) return (int) fail(EINVAL);
  g[0] = g[1] = ~0ULL;
  if (what == A64_RLIMIT_NOFILE) g[0] = 1024, g[1] = 4096;
  if (what == A64_RLIMIT_STACK) g[0] = 8 << 20;
  if (what == A64_RLIMIT_CORE) g[0] = 0;
  return 0;
#else
  return getrlimit(what, (struct rlimit *) g);
#endif
}
static int64_t g_times(int64_t *g) {
  int64_t tick = 1000000000 / sysconf(_SC_CLK_TCK);
  struct timespec t = {};
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
  if (g) g[0] = ((int64_t) t.tv_sec * 1000000000 + t.tv_nsec) / tick, g[1] = g[2] = g[3] = 0;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return ((int64_t) t.tv_sec * 1000000000 + t.tv_nsec) / tick;
}
static int g_uname(char *g) {
  static const char *const v[] = {"Linux", "localhost", "4.14.0", "#1 SMP PREEMPT", "aarch64", "localdomain"};
  static_assert(A64_SIZEOF_STRUCT_UTSNAME == 6 * 65);
  memset(g, 0, 6 * 65);
  for (int i = 0; i < 6; i++) strcpy(g + 65 * i, v[i]);
  return 0;
}
static int g_prctl(int op, uint64_t a) {
  switch (op) {
    case 15: return memcpy(thread()->name, (void *) (uintptr_t) a, strnlen((char *) (uintptr_t) a, 15) + 1), thread()->name[15] = 0, 0;
    case 16: return memcpy((void *) (uintptr_t) a, thread()->name, 16), 0;  // PR_SET_NAME, PR_GET_NAME
    case 3: return 1;                                                        // PR_GET_DUMPABLE
    case 4: case 0x53564d41: case 0x59616d61: return 0;                      // PR_SET_DUMPABLE, _VMA, _PTRACER
    default: return (int) fail(EINVAL);
  }
}

// pthread_attr_t: g_create's fields, then the stack of a running thread (pthread_getattr_np), which a
// garbage collector scans: the guest's own.
static int g_getattr_np(uint64_t t, GuestAttr *a) {
  std::lock_guard<std::mutex> g(threads_lock);
  auto it = threads.find((pthread_t) (uintptr_t) t);
  if (it == threads.end()) return ESRCH;
  memset(a, 0, sizeof(*a));
  a->stack_size = it->second->stack_size;
  a->stack_base = guest(it->second->stack);
  return 0;
}

static int g_dladdr(uint64_t addr, uint64_t *g) {  // Dl_info: file, base, symbol, its address
  ecv_lib *l = lib_of(addr);
  if (!l) return 0;
  g[0] = guest(l->d->name), g[1] = l->base, g[2] = g[3] = 0;
  for (auto &e : l->exports)
    if (e.second <= addr && e.second > g[3]) g[2] = guest(e.first.c_str()), g[3] = e.second;
  return 1;
}

static void init_processes() {
  environ_changed();
  data_syms["environ"] = guest(&guest_environ);
#define NO_PROCESS(...) +[](__VA_ARGS__) { return (int) fail(ENOSYS); }
  LIBCE("fork", NO_PROCESS());
  LIBCE("vfork", NO_PROCESS());
  LIBCE("execl", NO_PROCESS(uint64_t));
  LIBCE("execle", NO_PROCESS(uint64_t));
  LIBCE("execv", NO_PROCESS(uint64_t));
  LIBCE("execve", NO_PROCESS(uint64_t));
#undef NO_PROCESS
  LIBCE("waitpid", +[](int, int *, int) { return (int) fail(ECHILD); });
  LIBC("getppid", +[]() { return 1; });
  LIBC("getpgrp", (pid_t(*)()) getpid);
  LIBCE("getpgid", +[](int p) { return p == 0 || p == getpid() ? getpid() : (int) fail(ESRCH); });
  LIBCE("getsid", +[](int p) { return p == 0 || p == getpid() ? getpid() : (int) fail(ESRCH); });
  LIBCE("setpgid", +[](int, int) { return (int) fail(EPERM); });
  LIBCE("setsid", +[]() { return (int) fail(EPERM); });
  LIBCE("setenv", +[](const char *k, const char *v, int o) {
    int r = setenv(k, v, o);
    return environ_changed(), r;
  });
  LIBCE("unsetenv", +[](const char *k) {
    int r = unsetenv(k);
    return environ_changed(), r;
  });
  LIBCE("getrlimit", g_getrlimit);
  LIBCE("setrlimit", +[](int w, const uint64_t *r) {  // the process is the host's: accepted, without effect
    uint64_t now[2];
    if (g_getrlimit(w, now)) return -1;
    return r[0] > r[1] ? (int) fail(EINVAL) : r[1] > now[1] ? (int) fail(EPERM) : 0;
  });
  LIBCE("getrusage", g_getrusage);
  LIBCE("getpriority", +[](int, uint32_t) { return 0; });
  LIBCE("setpriority", +[](int, uint32_t, int) { return 0; });
  LIBC("times", g_times);
  LIBCE("uname", g_uname);
  LIBCE("prctl", g_prctl);
  LIBC("setlogmask", +[](int m) {
    static std::atomic<int> mask{255};
    return m ? mask.exchange(m) : mask.load();
  });
  LIBC("getpagesize", +[]() { return (int) sysconf(_SC_PAGESIZE); });
  LIBCE("chroot", +[](const char *) { return (int) fail(EPERM); });
  // No terminals.
  LIBCE("posix_openpt", +[](int) { return (int) fail(ENOENT); });
  LIBCE("grantpt", +[](int) { return (int) fail(ENOTTY); });
  LIBCE("unlockpt", +[](int) { return (int) fail(ENOTTY); });
  LIBCE("ptsname", +[](int) { return fail(ENOTTY), (uint64_t) 0; });
  LIBCE("tcgetpgrp", +[](int) { return (int) fail(ENOTTY); });
  // Scheduling: one class, every processor.
  LIBCE("sched_get_priority_max", +[](int p) { return p == A64_SCHED_FIFO || p == A64_SCHED_RR ? 99 : 0; });
  LIBCE("sched_get_priority_min", +[](int p) { return p == A64_SCHED_FIFO || p == A64_SCHED_RR ? 1 : 0; });
  LIBCP("pthread_setschedparam", +[](uint64_t, int, const void *) { return 0; });
  LIBCE("sched_getaffinity", +[](int, uint64_t n, uint8_t *set) {
    if (n < 8) return (int) fail(EINVAL);
    memset(set, 0, n);
    int64_t cpus = std::min<int64_t>(std::max<int64_t>(sysconf(_SC_NPROCESSORS_ONLN), 1), (int64_t) n * 8);
    for (int64_t i = 0; i < cpus; i++) set[i / 8] |= 1 << (i % 8);
    return 0;
  });
  LIBC("__sched_cpucount", +[](uint64_t n, const uint8_t *set) {
    int c = 0;
    for (uint64_t i = 0; i < n; i++) c += __builtin_popcount(set[i]);
    return c;
  });
  LIBCP("pthread_getattr_np", g_getattr_np);
  LIBCP("pthread_attr_getstack", +[](const GuestAttr *a, uint64_t *base, uint64_t *size) { return *base = a->stack_base, *size = a->stack_size, 0; });
  LIBCP("pthread_attr_getstacksize", +[](const GuestAttr *a, uint64_t *size) { return *size = a->stack_size, 0; });
  LIBCP("pthread_attr_getguardsize", +[](const GuestAttr *, uint64_t *n) { return *n = 0, 0; });
  LIBC("dladdr", g_dladdr);
  // A library that is loaded can be opened again; its handle is not used (dlsym looks through them all).
  LIBC("dlopen", +[](const char *name, int) {
    if (!name) return (uint64_t) 1;
    const char *base = strrchr(name, '/') ? strrchr(name, '/') + 1 : name;
    for (auto *l : libs)
      if (!strcmp(l->d->name, base) || std::string("lib") + l->d->name + ".so" == base) return guest(l);
    for (const char *own : {"libandroid.so", "liblog.so", "libc.so", "libm.so", "libdl.so"})  // the runtime's
      if (!strcmp(base, own)) return (uint64_t) 1;
#ifdef ECV_GLES
    for (const char *gl : {"libEGL.so", "libGLESv2.so", "libGLESv3.so"})
      if (!strcmp(base, gl)) return (uint64_t) 1;
#endif
    thread()->dl_error = std::string("dlopen failed: library \"") + name + "\" not found";
    return (uint64_t) 0;
  });
  LIBC("dlsym", +[](uint64_t, const char *name) {
    uint64_t a = find_symbol(name);
    if (!a) thread()->dl_error = std::string("undefined symbol: ") + name;
    return a;
  });
  LIBC("dlerror", +[]() {  // the last error, once
    Thread *t = thread();
    if (t->dl_error.empty()) return (const char *) nullptr;
    t->dl_shown.swap(t->dl_error);
    t->dl_error.clear();
    return t->dl_shown.c_str();
  });
}

// ---- files, strings, patterns ----

static int64_t iov_each(int fd, uint64_t iov, int n, bool out) {
  if (n < 0 || n > 1024) return fail(EINVAL);
  auto v = iov_in(iov, n);
  if (!out) {
    shared_before_read(fd);
    return io_blocking(fd, POLLIN, [&] { return readv(fd, v.data(), n); });
  }
  if (shared_count.load(std::memory_order_acquire)) {  // one by one: each goes to the mapping too
    int64_t done = 0;
    for (auto &b : v) {
      if (!b.iov_len) continue;
      ssize_t r = io_write(fd, b.iov_base, b.iov_len);
      if (r < 0) return done ? done : r;
      done += r;
      if ((size_t) r < b.iov_len) break;
    }
    return done;
  }
  return writev(fd, v.data(), n);
}
static const char *g_dirname(const char *p) {
  static thread_local std::string d;
  size_t n = p ? strlen(p) : 0;
  while (n > 1 && p[n - 1] == '/') n--;
  while (n && p[n - 1] != '/') n--;
  while (n > 1 && p[n - 1] == '/') n--;
  return d = n ? std::string(p, n) : ".", d.c_str();
}
static uint64_t g_strlcpy(char *d, const char *s, uint64_t n) {
  size_t len = strlen(s);
  if (n) {
    size_t k = std::min<uint64_t>(len, n - 1);
    memcpy(d, s, k), d[k] = 0;
  }
  return len;
}
static uint64_t g_strlcat(char *d, const char *s, uint64_t n) {
  size_t have = strnlen(d, (size_t) std::min<uint64_t>(n, SIZE_MAX));
  return have == n ? n + strlen(s) : have + g_strlcpy(d + have, s, n - have);
}

// regex_t {int magic; size_t re_nsub; const char *endp; void *guts}: the host's is behind the last one.
static regex_t *host_regex(uint64_t g) { return (regex_t *) (uintptr_t) at(g, 24); }
static int g_regcomp(uint64_t g, const char *pattern, int flags) {
  auto *r = new regex_t;
  int e = regcomp(r, pattern, (flags & A64_REG_EXTENDED ? REG_EXTENDED : 0) | (flags & A64_REG_ICASE ? REG_ICASE : 0) |
                                  (flags & A64_REG_NOSUB ? REG_NOSUB : 0) | (flags & A64_REG_NEWLINE ? REG_NEWLINE : 0));
  if (e) return delete r, e;
  at(g, 8) = r->re_nsub, at(g, 24) = guest(r);
  return 0;
}
static int g_regexec(uint64_t g, const char *s, uint64_t n, int64_t *m, int flags) {
  std::vector<regmatch_t> v(n + 1);
  std::string part;
  int64_t from = 0;
  if (flags & 4) {  // REG_STARTEND: the text is m[0]
    from = m[0];
    part.assign(s + from, (size_t) (m[1] - from));
    s = part.c_str();
  }
  int e = regexec(host_regex(g), s, (size_t) n, v.data(), (flags & A64_REG_NOTBOL ? REG_NOTBOL : 0) | (flags & A64_REG_NOTEOL ? REG_NOTEOL : 0));
  for (uint64_t i = 0; !e && i < n; i++) {
    m[2 * i] = v[i].rm_so < 0 ? -1 : v[i].rm_so + from;
    m[2 * i + 1] = v[i].rm_eo < 0 ? -1 : v[i].rm_eo + from;
  }
  return e;
}
static void g_regfree(uint64_t g) {
  if (regex_t *r = host_regex(g)) regfree(r), delete r;
  at(g, 24) = 0;
}

static const char *g_nl_langinfo(int item) {  // bionic has the C locale's only
  static const char *const days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
  static const char *const adays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char *const months[] = {"January", "February", "March", "April", "May", "June", "July", "August",
                                       "September", "October", "November", "December"};
  static const char *const amonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  auto in = [&](int first, int n) { return item >= first && item < first + n; };
  if (in(A64_DAY_1, 7)) return days[item - A64_DAY_1];
  if (in(A64_ABDAY_1, 7)) return adays[item - A64_ABDAY_1];
  if (in(A64_MON_1, 12)) return months[item - A64_MON_1];
  if (in(A64_ABMON_1, 12)) return amonths[item - A64_ABMON_1];
  switch (item) {
    case A64_CODESET: return "UTF-8";
    case A64_D_T_FMT: return "%F %T %z";
    case A64_D_FMT: return "%F";
    case A64_T_FMT: return "%T";
    case A64_T_FMT_AMPM: return "%I:%M:%S %p";
    case A64_AM_STR: return "AM";
    case A64_PM_STR: return "PM";
    case A64_RADIXCHAR: return ".";
    case A64_YESEXPR: return "^[yY]";
    case A64_NOEXPR: return "^[nN]";
    default: return "";
  }
}

// tsearch: a plain binary tree whose node starts with the key, as callers expect. Not balanced.
struct TreeNode {
  uint64_t key;
  TreeNode *child[2];
};
static TreeNode *&tree_root(uint64_t root) {  // the guest's void *root: 8 bytes, of which a wasm host's pointer is the low half
  return *(TreeNode **) (uintptr_t) root;
}
static TreeNode **tree_place(uint64_t key, uint64_t root, uint64_t cmp, TreeNode **parent) {
  TreeNode **p = &tree_root(root);
  while (*p) {
    int c = (int) guest_call(cmp, key, (*p)->key);
    if (!c) break;
    if (parent) *parent = *p;
    p = &(*p)->child[c > 0];
  }
  return p;
}
static TreeNode *g_tsearch(uint64_t key, uint64_t root, uint64_t cmp) {
  if (!root) return nullptr;
  TreeNode **p = tree_place(key, root, cmp, nullptr);
  if (!*p) *p = new TreeNode{key, {nullptr, nullptr}};
  return *p;
}
static TreeNode *g_tdelete(uint64_t key, uint64_t root, uint64_t cmp) {
  if (!root) return nullptr;
  TreeNode *parent = nullptr, **p = tree_place(key, root, cmp, &parent), *n = *p;
  if (!n) return nullptr;
  if (!n->child[0] || !n->child[1]) {
    *p = n->child[0] ? n->child[0] : n->child[1];
  } else {  // its successor takes its place
    TreeNode **q = &n->child[1];
    while ((*q)->child[0]) q = &(*q)->child[0];
    TreeNode *s = *q;
    *q = s->child[1];
    s->child[0] = n->child[0], s->child[1] = n->child[1];
    *p = s;
  }
  delete n;
  return parent ? parent : (TreeNode *) (uintptr_t) root;  // "a pointer to the parent", not null for the root
}
static void tree_walk(TreeNode *n, uint64_t fn, int depth) {
  if (!n->child[0] && !n->child[1]) return (void) guest_call(fn, guest(n), 3, depth);  // leaf
  guest_call(fn, guest(n), 0, depth);
  if (n->child[0]) tree_walk(n->child[0], fn, depth + 1);
  guest_call(fn, guest(n), 1, depth);
  if (n->child[1]) tree_walk(n->child[1], fn, depth + 1);
  guest_call(fn, guest(n), 2, depth);
}

static const char *guest_ctype;  // const char *_ctype_: the old BSD table, for characters -1 to 255
static void fill_ctype() {
  static char t[257];
  for (int c = 0; c < 128; c++) {
    int f = 0;
    if (c >= 'A' && c <= 'Z') f = 1;
    if (c >= 'a' && c <= 'z') f = 2;
    if (c >= '0' && c <= '9') f = 4;
    if (c == ' ') f = 0x88;
    if (c < 32 || c == 127) f = 0x20;
    if (c >= 9 && c <= 13) f = 0x28;
    if (c > 32 && c < 127 && !f) f = 0x10;
    if ((c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) f |= 0x40;
    t[c + 1] = (char) f;
  }
  guest_ctype = t;
}

static void init_more() {
  static uint64_t ctype_var;
  fill_ctype();
  ctype_var = guest(guest_ctype);
  data_syms["_ctype_"] = guest(&ctype_var);

  // The checked variants: a buffer overflow ends the process.
  LIBCE("__read_chk", +[](Fd fd, void *b, size_t n, uint64_t size) { return check_size(n, size, "read"), io_read(fd, b, n); });
  LIBCE("__write_chk", +[](Fd fd, const void *b, size_t n, uint64_t size) { return check_size(n, size, "write"), io_write(fd, b, n); });
  LIBCE("__pread_chk", +[](Fd fd, void *b, size_t n, off_t o, uint64_t size) { return check_size(n, size, "pread"), io_pread(fd, b, n, o); });
  LIBCE("__pwrite_chk", +[](Fd fd, const void *b, size_t n, off_t o, uint64_t size) { return check_size(n, size, "pwrite"), io_pwrite(fd, b, n, o); });
  LIBCE("__fwrite_chk", +[](const void *b, size_t n, size_t k, FILE *f, uint64_t size) { return check_size((uint64_t) n * k, size, "fwrite"), fwrite(b, n, k, f); });
  LIBCE("__readlink_chk", +[](const char *p, char *b, size_t n, uint64_t size) { return check_size(n, size, "readlink"), readlink(p, b, n); });
  LIBC("__memchr_chk", +[](const void *s, int c, size_t n, uint64_t size) { return check_size(n, size, "memchr"), (const void *) memchr(s, c, n); });
  LIBC("__strchr_chk", +[](const char *s, int c, uint64_t size) { return check_size(strnlen(s, (size_t) std::min<uint64_t>(size, SIZE_MAX)) + 1, size, "strchr"), (const char *) strchr(s, c); });
  LIBC("strlcpy", g_strlcpy);
  LIBC("strlcat", g_strlcat);
  LIBC("__strlcpy_chk", +[](char *d, const char *s, uint64_t n, uint64_t size) { return check_size(n, size, "strlcpy"), g_strlcpy(d, s, n); });
  LIBC("__strlcat_chk", +[](char *d, const char *s, uint64_t n, uint64_t size) { return check_size(n, size, "strlcat"), g_strlcat(d, s, n); });
  LIBC("__strncpy_chk2", +[](char *d, const char *s, uint64_t n, uint64_t size, uint64_t from) {
    check_size(n, size, "strncpy");
    check_size(std::min<uint64_t>(strnlen(s, (size_t) std::min(n, from)) + 1, n), from, "strncpy (source)");
    return strncpy(d, s, (size_t) n);
  });
  LIBC("__umask_chk", (mode_t(*)(mode_t)) umask);
  LIBC("umask", (mode_t(*)(mode_t)) umask);
  LIBCE("__openat_2", +[](int fd, const char *p, int flags) { return g_openat(fd, p, flags, 0); });

  LIBCE("readv", +[](Fd fd, uint64_t v, int n) { return iov_each(fd, v, n, false); });
  LIBCE("writev", +[](Fd fd, uint64_t v, int n) { return iov_each(fd, v, n, true); });
  LIBCE("pipe", (int (*)(int *)) pipe);
  LIBCE("pipe2", +[](int *p, int flags) { return pipe2(p, flags_to_host(flags)); });
  LIBCE("dup2", +[](int a, int b) { return g_dup2(a, b, 0); });
  LIBCE("dup3", +[](int a, int b, int flags) { return a == b ? (int) fail(EINVAL) : g_dup2(a, b, flags_to_host(flags)); });
  LIBCE("eventfd", +[](unsigned, int) { return (int) fail(ENOSYS); });  // callers fall back to a pipe
  LIBCE("chown", (int (*)(const char *, uid_t, gid_t)) chown);
  LIBCE("lchown", (int (*)(const char *, uid_t, gid_t)) lchown);
  LIBCE("fchown", (int (*)(int, uid_t, gid_t)) fchown);
  LIBCE("fdatasync", FD1((int (*)(int)) fdatasync));
  LIBCP("posix_fadvise", +[](int, int64_t, int64_t, int) { return 0; });
  // Locks are between processes, and there is one.
  LIBCE("flock", +[](Fd fd, int) { return fcntl(fd, F_GETFD) < 0 ? -1 : 0; });
  LIBCE("lockf", +[](Fd fd, int, int64_t) { return fcntl(fd, F_GETFD) < 0 ? -1 : 0; });
  LIBCE("fpathconf", +[](int, int name) { return g_pathconf("/", name); });
  LIBCE("dirfd", (int (*)(DIR *)) dirfd);
  LIBC("rewinddir", (void (*)(DIR *)) rewinddir);
  LIBC("telldir", +[](DIR *d) { return (int64_t) telldir(d); });
  LIBC("seekdir", +[](DIR *d, int64_t o) { seekdir(d, (long) o); });
  LIBCE("mkstemp", (int (*)(char *)) mkstemp);
  LIBCE("mkdtemp", (char *(*) (char *) ) mkdtemp);
  LIBCE("mkfifo", (int (*)(const char *, mode_t)) mkfifo);
  LIBCE("utime", +[](const char *p, const struct utimbuf *t) { return utime(p, t); });
  LIBCE("utimes", +[](const char *p, const struct timeval *t) { return utimes(p, t); });
  LIBCE("lutimes", +[](const char *p, const struct timeval *t) {
    if (!t) return utimensat(AT_FDCWD, p, nullptr, AT_SYMLINK_NOFOLLOW);
    struct timespec s[2];
    for (int i = 0; i < 2; i++) s[i].tv_sec = t[i].tv_sec, s[i].tv_nsec = t[i].tv_usec * 1000;
    return utimensat(AT_FDCWD, p, s, AT_SYMLINK_NOFOLLOW);
  });
  LIBCE("freopen", g_freopen);
  LIBC("setbuf", (void (*)(FILE *, char *)) setbuf);
  LIBC("perror", +[](const char *s) {
    const char *e = strerror(errno_to_host(thread()->err));
    if (s && *s) fprintf(host_std(2), "%s: %s\n", s, e);
    else fprintf(host_std(2), "%s\n", e);
  });
  LIBC("dirname", g_dirname);
  LIBC("fnmatch", +[](const char *p, const char *s, int g) {
    int h = (g & A64_FNM_NOESCAPE ? FNM_NOESCAPE : 0) | (g & A64_FNM_PATHNAME ? FNM_PATHNAME : 0) |
            (g & A64_FNM_PERIOD ? FNM_PERIOD : 0) | (g & 8 ? FNM_LEADING_DIR : 0) | (g & 16 ? FNM_CASEFOLD : 0);
    return fnmatch(p, s, h) ? (int) A64_FNM_NOMATCH : 0;
  });
  LIBC("regcomp", g_regcomp);
  LIBC("regexec", g_regexec);
  LIBC("regfree", g_regfree);
  LIBC("nl_langinfo", g_nl_langinfo);
  LIBCE("tsearch", g_tsearch);
  LIBC("tfind", +[](uint64_t key, uint64_t root, uint64_t cmp) { return root ? *tree_place(key, root, cmp, nullptr) : nullptr; });
  LIBC("tdelete", g_tdelete);
  LIBC("twalk", +[](TreeNode *n, uint64_t fn) {
    if (n && fn) tree_walk(n, fn, 0);
  });
  LIBC("memmem", (void *(*) (const void *, size_t, const void *, size_t)) memmem);
  LIBC("wcwidth", +[](uint32_t c) { return c ? wcwidth((wchar_t) c) : 0; });
  LIBCE("mblen", +[](const char *s, uint64_t n) { return g_mbtowc(nullptr, s, n); });
  LIBC("nan", (double (*)(const char *)) nan);
  LIBC("lgamma_r", (double (*)(double, int *)) lgamma_r);
  LIBC("tzset", (void (*)()) tzset);
  LIBCE("clock_getres", +[](int c, int64_t *g) {
    struct timespec t;
    int r = clock_getres((clockid_t) c, &t);
    if (!r && g) g[0] = t.tv_sec, g[1] = t.tv_nsec;
    return r;
  });
  LIBCE("ctime", +[](const time_t *t) {
    static thread_local char text[26];
    struct tm tm;
    return host_localtime(t, &tm) ? asctime_r(&tm, text) : nullptr;
  });
}

static void init_posix() {  // after init_libc's: a name added first stays
  init_signals();
  init_polling();
  init_mappings();
  init_sockets();
  init_users();
  init_processes();
  init_more();
}
