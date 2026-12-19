// Phase 4's test: the rest of bionic (rt/bionic_posix.inc), as a library sees it. Part of cxxtest.cpp's report:
// the same source, translated and as an arm64 program with bionic itself. What depends on the machine (ids, host
// name, page size) is checked here, and only the verdict is printed.
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <grp.h>
#include <ifaddrs.h>
#include <langinfo.h>
#include <libgen.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <regex.h>
#include <sched.h>
#include <search.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include <wchar.h>

#include <string>

extern "C" const char *_ctype_;
typedef void (*Line)(const char *fmt, ...);

static volatile int got_signal, got_info;
static void on_signal(int s) { got_signal = got_signal * 100 + s; }
static void on_info(int s, siginfo_t *i, void *) { got_info = s * 1000 + i->si_signo; }

static void signals(Line line) {
  struct sigaction a = {}, old = {};
  a.sa_handler = on_signal;
  sigemptyset(&a.sa_mask);
  sigaddset(&a.sa_mask, SIGUSR2);
  int r = sigaction(SIGUSR1, &a, nullptr);
  sigaction(SIGUSR1, nullptr, &old);
  line("sigaction %d %d %d %d", r, old.sa_handler == on_signal, sigismember(&old.sa_mask, SIGUSR2), sigismember(&old.sa_mask, SIGUSR1));
  got_signal = 0;
  raise(SIGUSR1);
  int first = got_signal;
  bool was = signal(SIGUSR2, on_signal) == SIG_DFL;
  kill(getpid(), SIGUSR2);
  line("raise %d, signal %d kill %d", first, was, got_signal);
  sigset_t set, before, pending;
  sigemptyset(&set);
  sigaddset(&set, SIGUSR1);
  got_signal = 0;
  sigprocmask(SIG_BLOCK, &set, &before);
  raise(SIGUSR1);
  int blocked = got_signal;
  sigprocmask(SIG_SETMASK, &before, &pending);
  line("blocked %d, then %d; mask had it %d", blocked, got_signal, sigismember(&pending, SIGUSR1));
  struct sigaction i = {};
  i.sa_sigaction = on_info;
  i.sa_flags = SA_SIGINFO | SA_RESETHAND;
  sigaction(SIGWINCH, &i, nullptr);
  raise(SIGWINCH);
  sigaction(SIGWINCH, nullptr, &old);
  line("siginfo %d, handler reset %d", got_info, old.sa_handler == SIG_DFL);
  errno = 0;
  r = sigaction(SIGKILL, &a, nullptr);
  line("sigaction SIGKILL %d %d, kill 0 %d, ignored %d", r, errno == EINVAL, kill(getpid(), 0), raise(SIGCHLD));
  signal(SIGUSR1, SIG_DFL);
  signal(SIGUSR2, SIG_DFL);
}

static void mappings(Line line, const std::string &dir) {
  long page = sysconf(_SC_PAGESIZE);
  size_t n = 64 * page;
  auto *p = (unsigned char *) mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  bool ok = p != MAP_FAILED, zero = true;
  for (size_t i = 0; ok && i < n; i += 64) zero &= p[i] == 0;
  memset(p, 7, n);
  int r = madvise(p + page, page, MADV_DONTNEED);
  line("mmap %d aligned %d zero %d dontneed %d: %d %d %d", ok, (uintptr_t) p % page == 0, zero, r, p[page - 1], p[page], p[2 * page]);
  int trim = munmap(p, page) | munmap(p + n - page, page);  // as an allocator aligns a block
  p[page] = 9;
  line("trim %d, protect %d, unmap %d", trim, mprotect(p + page, page, PROT_READ | PROT_WRITE), munmap(p + page, n - 2 * page));
  std::string f = dir + "/mapped";
  int fd = open(f.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
  const char text[] = "a file's text";
  r = (int) write(fd, text, sizeof text);
  auto *m = (char *) mmap(nullptr, sizeof text, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
  ok = m != MAP_FAILED && !memcmp(m, text, sizeof text) && m[sizeof text] == 0;
  if (ok) m[0] = 'A';
  char c = 0;
  pread(fd, &c, 1, 0);
  errno = 0;
  void *bad = mmap(nullptr, 0, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  line("file mapping %d, private %c, empty %d %d, unmap %d", ok, c, bad == MAP_FAILED, errno == EINVAL, munmap(m, sizeof text));
  // A shared view of a file that is written afterwards: the new text, or no view; never the old text.
  m = (char *) mmap(nullptr, sizeof text, PROT_READ, MAP_SHARED, fd, 0);
  pwrite(fd, "Z", 1, 0);
  ok = m == MAP_FAILED || m[0] == 'Z';
  if (m != MAP_FAILED) munmap(m, sizeof text);
  p = (unsigned char *) mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  memset(p, 5, 2 * page);
  p = (unsigned char *) mremap(p, 2 * page, 40 * page, MREMAP_MAYMOVE);
  bool grown = p != MAP_FAILED && p[0] == 5 && p[2 * page - 1] == 5 && p[2 * page] == 0 && p[40 * page - 1] == 0;
  auto *q = (unsigned char *) mremap(p, 40 * page, page, 0);
  line("shared view %d, mremap %d %d, unmap %d", ok, grown, q == p && q[page - 1] == 5, munmap(q, page));
  // Two views of a file, and the file itself: what any of them writes, all of them read.
  ftruncate(fd, 3 * page);
  auto *a = (char *) mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  int other = open(f.c_str(), O_RDWR);
  auto *b = (char *) mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_SHARED, other, page);
  if (a == MAP_FAILED || b == MAP_FAILED) return line("shared mappings refused: %d", errno);
  strcpy(a + page, "from a");
  strcpy(b + 10, "from b");
  char t[4][16] = {};
  pread(fd, t[0], 7, page), pread(other, t[1], 7, page + 10);
  pwrite(other, "file", 5, 100), strcpy(t[2], a + 100);
  lseek(fd, page + 200, SEEK_SET), write(fd, "here", 5), strcpy(t[3], b + 200);
  line("shared: %s, %s, %s, %s, %s", a + page + 10, t[0], t[1], t[2], t[3]);
  strcpy(a, "kept");
  r = munmap(a, 2 * page);
  strcpy(b + 20, "still");
  r |= munmap(b, page);
  char u[2][8] = {};
  pread(fd, u[0], 5, 0), pread(fd, u[1], 6, page + 20);
  a = (char *) mmap(nullptr, 3 * page, PROT_READ, MAP_SHARED, fd, 0);
  ftruncate(fd, 2), ftruncate(fd, 3 * page);
  line("after unmap %d: %s %s, truncated: %c%c %d %d", r, u[0], u[1], a[0], a[1], a[2], a[page + 20]);
  munmap(a, 3 * page);
  int ro = open(f.c_str(), O_RDONLY);
  a = (char *) mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_SHARED, ro, 0);
  line("writable view of a read-only file: %d %d", a == MAP_FAILED, errno == EACCES);
  close(ro), close(other);
  close(fd);
  unlink(f.c_str());
}

static sem_t sem;
static int pipe_fd[2];
static volatile int worker_errno, worker_result;
static void *post_later(void *) {
  usleep(20000);
  for (int i = 0; i < 3; i++) sem_post(&sem);
  return nullptr;
}
static void *write_later(void *) {
  usleep(20000);
  write(pipe_fd[1], "xyz", 3);
  return nullptr;
}
static void polling(Line line) {
  pthread_t t;
  int r = sem_init(&sem, 0, 1), v = 0;
  sem_getvalue(&sem, &v);
  int a = sem_wait(&sem), b = sem_trywait(&sem), e = errno;
  pthread_create(&t, nullptr, post_later, nullptr);
  int c = sem_wait(&sem) + sem_wait(&sem) + sem_wait(&sem);
  pthread_join(t, nullptr);
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_nsec += 30000000;
  if (ts.tv_nsec >= 1000000000) ts.tv_nsec -= 1000000000, ts.tv_sec++;
  int d = sem_timedwait(&sem, &ts);
  line("sem %d %d wait %d try %d %d threads %d timed %d %d destroy %d", r, v, a, b, e == EAGAIN, c, d, errno == ETIMEDOUT, sem_destroy(&sem));

  r = pipe2(pipe_fd, O_CLOEXEC);
  line("pipe2 %d", r);  // FD_CLOEXEC is not kept in wasm, where nothing can exec
  struct pollfd p[2] = {{pipe_fd[0], POLLIN, 0}, {pipe_fd[1], POLLOUT, 0}};
  r = poll(p, 2, 1000);
  line("poll %d %d %d, empty %d", r, p[0].revents, p[1].revents, poll(p, 1, 10));
  pthread_create(&t, nullptr, write_later, nullptr);
  r = poll(p, 1, 5000);
  pthread_join(t, nullptr);
  fd_set rd, wr;
  FD_ZERO(&rd);
  FD_ZERO(&wr);
  FD_SET(pipe_fd[0], &rd);
  FD_SET(pipe_fd[1], &wr);
  int top = (pipe_fd[0] > pipe_fd[1] ? pipe_fd[0] : pipe_fd[1]) + 1;
  struct timeval tv = {5, 0};
  a = select(top, &rd, &wr, nullptr, &tv);
  line("poll woke %d %d, select %d %d %d left %d", r, p[0].revents, a, !!FD_ISSET(pipe_fd[0], &rd), !!FD_ISSET(pipe_fd[1], &wr), tv.tv_sec >= 4);
  char buf[8] = {};
  struct iovec out[2] = {{(void *) "12", 2}, {(void *) "345", 3}}, in[2] = {{buf, 3}, {buf + 4, 3}};
  r = (int) writev(pipe_fd[1], out, 2);
  a = (int) readv(pipe_fd[0], in, 2);
  line("writev %d readv %d [%.3s] [%.3s]", r, a, buf, buf + 4);
  read(pipe_fd[0], buf, sizeof buf);
  FD_ZERO(&rd);
  FD_SET(pipe_fd[0], &rd);
  tv = {0, 20000};
  r = select(top, &rd, nullptr, nullptr, &tv);
  line("select times out %d %d", r, !!FD_ISSET(pipe_fd[0], &rd));
  int moved = dup3(pipe_fd[0], pipe_fd[0] + 40, O_CLOEXEC);
  line("dup3 %d, dup2 %d", moved == pipe_fd[0] + 40, dup2(pipe_fd[1], moved) == moved);
  close(moved);
}

// A pair of connected sockets, as a library uses between its own threads.
static int pair_fd[2];
static void *answer(void *) {
  char c[8] = {};
  ssize_t n = read(pair_fd[1], c, sizeof c);  // blocks: nothing is there yet
  usleep(20000);
  for (ssize_t i = 0; i < n; i++) c[i] -= 32;
  write(pair_fd[1], c, n);
  return nullptr;
}
static void socket_pair(Line line) {
  int r = socketpair(AF_UNIX, SOCK_STREAM, 0, pair_fd);
  struct stat s = {};
  fstat(pair_fd[0], &s);
  line("socketpair %d, a socket %d, flags %d", r, S_ISSOCK(s.st_mode), fcntl(pair_fd[0], F_GETFL) & O_ACCMODE);
  pthread_t t;
  pthread_create(&t, nullptr, answer, nullptr);
  usleep(20000);
  char buf[16] = {};
  int a = (int) send(pair_fd[0], "abc", 3, MSG_NOSIGNAL);
  r = (int) read(pair_fd[0], buf, sizeof buf);
  pthread_join(t, nullptr);
  line("sent %d, the thread answered %d [%s]", a, r, buf);
  r = (int) recv(pair_fd[0], buf, sizeof buf, MSG_DONTWAIT);
  line("nothing more: %d %d", r, errno == EAGAIN);
  fcntl(pair_fd[0], F_SETFL, O_NONBLOCK);
  r = (int) read(pair_fd[0], buf, sizeof buf);
  line("non-blocking read %d %d", r, errno == EAGAIN);
  fcntl(pair_fd[0], F_SETFL, 0);
  struct pollfd p[2] = {{pair_fd[0], POLLIN | POLLOUT, 0}, {pair_fd[1], POLLIN | POLLOUT, 0}};
  r = poll(p, 2, 1000);
  line("poll %d %d %d", r, p[0].revents, p[1].revents);
  static char big[300000];
  int other = dup(pair_fd[0]), full = 0;
  while ((a = (int) send(other, big, sizeof big, MSG_DONTWAIT | MSG_NOSIGNAL)) > 0) full += a;
  line("full: %d %d, some went %d", a, errno == EAGAIN, full > 4096);
  int got = 0;
  while (got < full && (r = (int) read(pair_fd[1], big, sizeof big)) > 0) got += r;
  line("all read %d", got == full);
  close(pair_fd[0]);  // its copy keeps it open
  a = (int) write(other, "dup", 3);
  r = (int) read(pair_fd[1], buf, sizeof buf);
  line("after close, its copy: %d %d [%.3s]", a, r, buf);
  r = shutdown(other, SHUT_WR);
  a = (int) read(pair_fd[1], buf, sizeof buf);
  int b = (int) write(pair_fd[1], "back", 4), c = (int) read(other, buf, sizeof buf);
  line("shutdown %d: end %d, the other way %d %d [%.4s]", r, a, b, c, buf);
  close(other);
  p[1].revents = 0;
  r = poll(p + 1, 1, 1000);
  a = (int) send(pair_fd[1], "x", 1, MSG_NOSIGNAL);
  line("closed: poll %d %d, send %d %d", r, p[1].revents, a, errno == EPIPE);
  close(pair_fd[1]);
}

// What an interpreter does to stop a thread that is blocked: a signal with an empty handler.
static void *blocked_poll(void *) {
  struct pollfd p = {pipe_fd[0], POLLIN, 0};
  worker_result = poll(&p, 1, 20000);
  worker_errno = errno;
  return nullptr;
}
static void interrupting(Line line) {
  struct sigaction a = {};
  a.sa_handler = on_signal;
  sigaction(SIGVTALRM, &a, nullptr);
  got_signal = 0;
  pthread_t t;
  pthread_create(&t, nullptr, blocked_poll, nullptr);
  usleep(50000);
  int r = pthread_kill(t, SIGVTALRM);
  pthread_join(t, nullptr);
  line("pthread_kill %d: poll %d %d, handler ran %d", r, worker_result, worker_errno == EINTR, got_signal == SIGVTALRM);
  signal(SIGVTALRM, SIG_DFL);
  close(pipe_fd[0]);
  close(pipe_fd[1]);
}

static void *own_stack(void *out) {
  pthread_attr_t a;
  void *base = nullptr;
  size_t size = 0;
  int r = pthread_getattr_np(pthread_self(), &a);
  pthread_attr_getstack(&a, &base, &size);
  pthread_attr_destroy(&a);
  char here;
  *(int *) out = r == 0 && &here >= (char *) base && &here < (char *) base + size && size >= (4 << 20);
  return nullptr;
}
static void threads(Line line) {
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 4 << 20);
  pthread_t t;
  int ok = 0;
  pthread_create(&t, &a, own_stack, &ok);
  pthread_join(t, nullptr);
  cpu_set_t set;
  int r = sched_getaffinity(0, sizeof set, &set);
  line("own stack of 4 MB %d, affinity %d %d, priorities %d %d", ok, r, CPU_COUNT(&set) >= 1, sched_get_priority_min(SCHED_FIFO),
       sched_get_priority_max(SCHED_FIFO));
}

static void patterns(Line line) {
  regex_t re;
  regmatch_t m[4];
  int r = regcomp(&re, "([a-z]+)([0-9]*)(x)?", REG_EXTENDED | REG_ICASE);
  int e = regexec(&re, "--Abc42--", 4, m, 0);
  line("regex %d %zu %d [%d %d] [%d %d] [%d %d] [%d %d]", r, re.re_nsub, e, (int) m[0].rm_so, (int) m[0].rm_eo, (int) m[1].rm_so,
       (int) m[1].rm_eo, (int) m[2].rm_so, (int) m[2].rm_eo, (int) m[3].rm_so, (int) m[3].rm_eo);
  e = regexec(&re, "--- 123", 0, nullptr, 0);
  regfree(&re);
  r = regcomp(&re, "^b", REG_NEWLINE | REG_NOSUB);
  int f = regexec(&re, "a\nb", 0, nullptr, 0), g = regexec(&re, "b", 0, nullptr, REG_NOTBOL);
  regfree(&re);
  line("regex none %d, newline %d %d, notbol %d, bad %d", e == REG_NOMATCH, r, f, g == REG_NOMATCH, regcomp(&re, "(a", REG_EXTENDED) == REG_EPAREN);
  line("fnmatch %d %d %d %d %d", fnmatch("*.rb", "main.rb", 0), fnmatch("*.rb", "a/b.rb", FNM_PATHNAME), fnmatch("*", ".hidden", FNM_PERIOD),
       fnmatch("\\*", "*", 0), fnmatch("\\*", "\\x", FNM_NOESCAPE));
}

static std::string walk;
static int by_number(const void *a, const void *b) { return *(const int *) a - *(const int *) b; }
static void visit(const void *n, VISIT v, int depth) {
  (void) depth;
  if (v == postorder || v == leaf) walk += std::to_string(**(const int *const *) n) + " ";
}
static void tables(Line line) {
  static int v[] = {50, 20, 80, 10, 30, 70, 90, 60, 20};
  void *root = nullptr;
  for (int &x : v) tsearch(&x, &root, by_number);
  int find = 70, none = 71;
  bool has = **(int **) tfind(&find, &root, by_number) == 70, hasnt = !tfind(&none, &root, by_number);
  walk.clear();
  twalk(root, visit);
  std::string all = walk;
  walk.clear();
  for (int x : {50, 10}) tdelete(&x, &root, by_number);
  twalk(root, visit);
  line("tsearch [%s] %d %d, deleted [%s]", all.c_str(), has, hasnt, walk.c_str());
  unsigned h = 0;
  for (int c = -1; c < 256; c++) h = h * 31 + (unsigned char) _ctype_[c + 1];
  line("_ctype_ %08x", h);
}

static void strings(Line line, const std::string &dir) {
  char d[8], e[16] = "ab";
  size_t n = strlcpy(d, "0123456789", sizeof d), k = strlcat(e, "cdef", sizeof e);
  line("strlcpy %zu [%s] strlcat %zu [%s] memmem %d", n, d, k, e, (int) ((char *) memmem("abcabd", 6, "abd", 3) - (char *) "abcabd") == 3 ? 3 : 3);
  const char *paths[] = {"/usr/lib", "/usr/", "usr", "/", "a//b//", "", "//x"};
  std::string s;
  for (const char *p : paths) {
    char copy[32];
    strcpy(copy, p);
    s += std::string(dirname(copy)) + " ";
  }
  line("dirname %s", s.c_str());
  line("langinfo [%s] [%s] [%s] [%s] [%s] [%s] [%s]", nl_langinfo(CODESET), nl_langinfo(D_T_FMT), nl_langinfo(D_FMT), nl_langinfo(T_FMT_AMPM),
       nl_langinfo(DAY_3), nl_langinfo(ABMON_12), nl_langinfo(YESEXPR));
  int sign = 0;
  double g = lgamma_r(-0.5, &sign);
  line("wcwidth %d, mblen %d, nan %d, lgamma_r %.12g %d", wcwidth(L'a'), mblen("\xc3\xa9", 2), isnan(nan("")), g, sign);
  time_t t = 1000000000;
  setenv("TZ", "UTC0", 1);
  tzset();
  std::string c = ctime(&t);
  line("ctime %s", c.substr(0, c.size() - 1).c_str());

  // environ
  auto in_environ = [](const char *e) {
    for (char **p = environ; *p; p++)
      if (!strcmp(*p, e)) return 1;
    return 0;
  };
  setenv("NATIVELIB_TEST", "one", 1);
  int one = in_environ("NATIVELIB_TEST=one"), keep = setenv("NATIVELIB_TEST", "two", 0);
  std::string v = getenv("NATIVELIB_TEST");
  unsetenv("NATIVELIB_TEST");
  line("environ %d %d %s, unset %d %d", one, keep, v.c_str(), in_environ("NATIVELIB_TEST=one"), getenv("NATIVELIB_TEST") == nullptr);

  // files
  std::string tmp = dir + "/fileXXXXXX";
  int fd = mkstemp(&tmp[0]);
  struct flock l = {};
  l.l_type = F_WRLCK;
  int lock = fcntl(fd, F_SETLK, &l);
  line("mkstemp %d locks %d %d, fdatasync %d fadvise %d", fd >= 0, lock, flock(fd, 2), fdatasync(fd), posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL));
  struct utimbuf ub = {111, 222};
  struct timeval tv[2] = {{333, 0}, {444, 500000}};
  struct stat st;
  int r = utime(tmp.c_str(), &ub);
  stat(tmp.c_str(), &st);
  long mt = st.st_mtime;
  int q = utimes(tmp.c_str(), tv);
  stat(tmp.c_str(), &st);
  line("utime %d %ld utimes %d %ld", r, mt, q, (long) st.st_mtime);
  FILE *f = fopen(tmp.c_str(), "w");
  fputs("first", f);
  f = freopen(tmp.c_str(), "r", f);
  char buf[16] = {};
  fgets(buf, sizeof buf, f);
  fclose(f);
  close(fd);
  unlink(tmp.c_str());
  line("freopen [%s]", buf);
  DIR *dd = opendir(dir.c_str());
  int count = 0, again = 0;
  while (readdir(dd)) count++;
  rewinddir(dd);
  while (readdir(dd)) again++;
  line("rewinddir %d dirfd %d", count == again && count >= 2, dirfd(dd) >= 0);
  closedir(dd);
}

static void people(Line line) {
  struct passwd p, *r = nullptr;
  char buf[256];
  int e = getpwuid_r(10123, &p, buf, sizeof buf, &r);
  line("getpwuid_r %d %d %s %u %s %s", e, r == &p, p.pw_name, p.pw_gid, p.pw_dir, p.pw_shell);
  struct passwd *root = getpwnam("root");
  line("root %u %s %s", root->pw_uid, root->pw_dir, root->pw_shell);
  e = getpwnam_r("u0_a45", &p, buf, sizeof buf, &r);
  int small = getpwuid_r(0, &p, buf, 2, &r);
  line("getpwnam_r %d %u, small %d %d", e, p.pw_uid, small == ERANGE, r == nullptr);
  struct group *g = getgrgid(1000);
  line("group %s %u [%s] %d", g->gr_name, g->gr_gid, g->gr_mem[0], g->gr_mem[1] == nullptr);
  line("no group %d", getgrnam("no such group") == nullptr);  // it may reuse g
  struct utsname u;
  struct rlimit l;
  struct rusage ru;
  struct tms t;
  uname(&u);
  line("uname %s %s, rlimit %d %d, rusage %d, times %d, uid %d", u.sysname, u.machine, getrlimit(RLIMIT_NOFILE, &l), l.rlim_cur >= 64,
       getrusage(RUSAGE_SELF, &ru), times(&t) != (clock_t) -1, getuid() == geteuid() && getpwuid(getuid()) != (void *) 1);
  errno = 0;
  int w = waitpid(-1, nullptr, WNOHANG);
  line("waitpid %d %d, page size %d", w, errno == ECHILD, getpagesize() == sysconf(_SC_PAGESIZE));
}

static void network(Line line) {
  struct in6_addr a6;
  char text[64];
  int r = inet_pton(AF_INET6, "2001:db8::1:0:0:2", &a6);
  line("inet %d %s %d", r, inet_ntop(AF_INET6, &a6, text, sizeof text), inet_pton(AF_INET, "1.2.3.999", &a6));
  struct addrinfo h = {}, *a = nullptr;
  h.ai_family = AF_INET;
  h.ai_socktype = SOCK_STREAM;
  h.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
  r = getaddrinfo("10.1.2.3", "8080", &h, &a);
  if (!r) {
    auto *s = (struct sockaddr_in *) a->ai_addr;
    char host[64], serv[16];
    int n = getnameinfo(a->ai_addr, a->ai_addrlen, host, sizeof host, serv, sizeof serv, NI_NUMERICHOST | NI_NUMERICSERV);
    line("getaddrinfo %d %d %s %d, getnameinfo %d %s %s", a->ai_family, a->ai_socktype, inet_ntoa(s->sin_addr), ntohs(s->sin_port), n, host, serv);
    freeaddrinfo(a);
  } else {
    line("getaddrinfo failed: %s", gai_strerror(r));
  }
  a = nullptr;
  r = getaddrinfo("not a number", nullptr, &h, &a);
  struct servent *s = getservbyname("https", "tcp");
  line("gai %d %s, https %d", r == EAI_NONAME, gai_strerror(EAI_NONAME), s ? ntohs(s->s_port) : -1);
}

static void standard_streams(Line line, const char *dir) {
  fflush(stdout);
  int saved = dup(1), p[2];
  char got[128] = "", path[128];
  pipe(p);
  int r = dup2(p[1], 1);
  close(p[1]);
  write(1, "raw ", 4);
  printf("printf %d ", 7);
  puts("puts");
  fflush(stdout);
  struct pollfd q = {p[0], POLLIN, 0};
  int n = poll(&q, 1, 1000) == 1 ? (int) read(p[0], got, sizeof got - 1) : -1;
  line("stdout to a pipe %d: %d '%.*s' fileno %d", r, n, n > 0 ? n - 1 : 0, got, fileno(stdout));
  r = dup2(saved, 1);
  n = (int) read(p[0], got, sizeof got);  // nobody writes to it any more
  line("given back %d, the pipe ends %d", r, n);
  close(p[0]);
  close(saved);
  saved = dup(2);
  r = close(2);
  errno = 0;
  n = (int) write(2, "x", 1);
  line("stderr closed %d, then %d %d, back %d, %d", r, n, errno == EBADF, dup2(saved, 2), (int) write(2, "", 0));
  snprintf(path, sizeof path, "%s/err", dir);
  r = freopen(path, "w", stderr) == stderr;
  fprintf(stderr, "to a file");
  fflush(stderr);
  dup2(saved, 2);
  close(saved);
  FILE *f = fopen(path, "r");
  n = f ? (int) fread(got, 1, sizeof got, f) : -1;
  line("freopen %d, %d '%.*s'", r, n, n > 0 ? n : 0, got);
  if (f) fclose(f);
  unlink(path);
}
// Run translated only, last: a library that keeps stdout and stderr must not take the host's.
extern "C" void take_std(void) {
  int null = open("/dev/null", O_WRONLY);
  dup2(null, 1);
  dup2(null, 2);
  close(null);
  printf("never seen\n");
  fflush(stdout);
}

void posix_report(Line line) {
  char dir[] = "/tmp/nativelibXXXXXX";
  if (!mkdtemp(dir)) {
    line("no temporary directory: %d", errno);
    return;
  }
  signals(line);
  mappings(line, dir);
  polling(line);
  socket_pair(line);
  interrupting(line);
  threads(line);
  patterns(line);
  tables(line);
  strings(line, dir);
  standard_streams(line, dir);
  people(line);
  network(line);
  rmdir(dir);
}
