#include <poll.h>
// Shared mappings of files (mmap with MAP_SHARED), such as the index of SQLite's write-ahead log.
//
// Neither host can map a file into this memory, so a range of a file that is mapped shared is a block of the heap, one
// for all its mappings. The file functions below keep it and the file the same: what is written to the file goes to
// the block too, and a block that can be written is stored before the file is read, at msync, when its last page is
// unmapped, and at exit. Only this process sees the block. Not covered: stdio on a file while it is mapped.

struct SharedFile {
  int fd;  // its own: keeps the file while it is mapped
  dev_t dev;
  ino_t ino;
  uint64_t off, size;
  uint8_t *p;
  bool writable;
  std::vector<uint32_t> users;  // mappings of each page
  uint64_t used;                // their sum
};
static const uint64_t SHARED_PAGE = 4096;
LASTING static std::vector<SharedFile> shared_files;
LASTING static std::mutex shared_lock;
static std::atomic<int> shared_count;  // without any, the file functions cost nothing more

static void shared_store(SharedFile &s) {  // holding shared_lock
  struct stat st;
  if (!s.writable || fstat(s.fd, &st) || (uint64_t) st.st_size <= s.off) return;
  uint64_t n = std::min<uint64_t>(s.size, (uint64_t) st.st_size - s.off);
  for (uint64_t done = 0; done < n;) {
    ssize_t r = pwrite(s.fd, s.p + done, (size_t) (n - done), (off_t) (s.off + done));
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) die("a shared file mapping could not be stored: %s", strerror(errno));
    done += r;
  }
}
static void shared_store_all() {
  std::lock_guard<std::mutex> g(shared_lock);
  for (auto &s : shared_files) shared_store(s);
}
template <class F> static void shared_each(int fd, F f) {  // the blocks of fd's file
  if (!shared_count.load(std::memory_order_acquire)) return;
  int e = errno;
  struct stat st;
  if (!fstat(fd, &st)) {
    std::lock_guard<std::mutex> g(shared_lock);
    for (auto &s : shared_files)
      if (s.dev == st.st_dev && s.ino == st.st_ino) f(s, st);
  }
  errno = e;
}
static void shared_before_read(int fd) {
  shared_each(fd, [](SharedFile &s, struct stat &) { shared_store(s); });
}
static void shared_written(int fd, const uint8_t *b, uint64_t n, uint64_t at) {
  shared_each(fd, [&](SharedFile &s, struct stat &) {
    uint64_t lo = std::max(at, s.off), hi = std::min(at + n, s.off + s.size);
    if (lo < hi) memcpy(s.p + (lo - s.off), b + (lo - at), (size_t) (hi - lo));
  });
}
static void shared_truncated(int fd) {
  shared_each(fd, [](SharedFile &s, struct stat &st) {
    uint64_t keep = (uint64_t) st.st_size > s.off ? (uint64_t) st.st_size - s.off : 0;
    if (keep < s.size) memset(s.p + keep, 0, (size_t) (s.size - keep));
  });
}
static int shared_truncated_at(const char *path, int r) {
  if (!r && shared_count.load(std::memory_order_acquire)) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) die("cannot look at %s after truncating it", path);
    shared_truncated(fd), close(fd);
  }
  return r;
}

// n: a multiple of the page. 0: failed, with errno.
static uint8_t *shared_map(uint64_t n, bool write, int fd, uint64_t off) {
  struct stat st;
  int mode = fcntl(fd, F_GETFL);
  if (mode < 0 || fstat(fd, &st)) return nullptr;
  if (!S_ISREG(st.st_mode)) return fail(ENODEV), nullptr;
  if ((mode & O_ACCMODE) == O_WRONLY || (write && (mode & O_ACCMODE) != O_RDWR)) return fail(EACCES), nullptr;
  if (off + n < off || too_big(n)) return fail(ENOMEM), nullptr;
  std::lock_guard<std::mutex> g(shared_lock);
  for (auto &s : shared_files) {
    if (s.dev != st.st_dev || s.ino != st.st_ino || off >= s.off + s.size || s.off >= off + n) continue;
    // A block cannot move or grow while it is in use: only a part of one can be mapped again.
    if (off < s.off || off + n > s.off + s.size) return fail(ENOMEM), nullptr;
    if (write && !s.writable) {
      int own = dup(fd);
      if (own < 0) return nullptr;
      close(s.fd), s.fd = own, s.writable = true;
    }
    for (uint64_t k = (off - s.off) / SHARED_PAGE, e = k + n / SHARED_PAGE; k < e; k++) s.users[k]++;
    s.used += n / SHARED_PAGE;
    return s.p + (off - s.off);
  }
  uint64_t align = std::max<uint64_t>((uint64_t) sysconf(_SC_PAGESIZE), 16384), size = (n + align - 1) & ~(align - 1);
  auto *p = (uint8_t *) aligned_alloc((size_t) align, (size_t) size);
  if (!p) return fail(ENOMEM), nullptr;
  memset(p, 0, (size_t) size);
  int own = dup(fd);
  for (uint64_t done = 0; own >= 0 && done < n;) {
    ssize_t r = pread(fd, p + done, (size_t) (n - done), (off_t) (off + done));
    if (r == 0) break;
    if (r > 0) done += r;
    else if (errno != EINTR) {
      int e = errno;
      close(own), own = -1, errno = e;
    }
  }
  if (own < 0) {
    int e = errno;
    free(p);
    return fail(e), nullptr;
  }
  static bool at_exit = (atexit(shared_store_all), true);
  (void) at_exit;
  shared_files.push_back({own, st.st_dev, st.st_ino, off, n, p, write, std::vector<uint32_t>(n / SHARED_PAGE, 1), n / SHARED_PAGE});
  shared_count++;
  return p;
}
// Whether [p, p+n) lies in a shared mapping; f is called with it.
template <class F> static bool shared_at(uint64_t p, uint64_t n, F f) {
  if (!shared_count.load(std::memory_order_acquire)) return false;
  std::lock_guard<std::mutex> g(shared_lock);
  for (auto it = shared_files.begin(); it != shared_files.end(); ++it) {
    uint64_t b = guest(it->p);
    if (p < b || p >= b + it->size) continue;
    if (p + n > b + it->size) die("a range that starts in a shared file mapping and ends outside it");
    f(it);
    return true;
  }
  return false;
}
static bool shared_unmap(uint64_t p, uint64_t n) {
  return shared_at(p, n, [&](std::vector<SharedFile>::iterator s) {
    for (uint64_t k = (p - guest(s->p)) / SHARED_PAGE, e = k + n / SHARED_PAGE; k < e; k++)
      if (s->users[k]) s->users[k]--, s->used--;
    if (s->used) return;
    shared_store(*s);
    close(s->fd), free(s->p);
    shared_files.erase(s);
    shared_count--;
  });
}

// ---- the file functions ----

static int io_opened(int fd, int flags) {  // host flags
  if (fd >= 0 && (flags & O_TRUNC)) shared_truncated(fd);
  return fd;
}
// Emscripten's pipes never block, whatever their flags: waits for what a blocking descriptor is to wait for.
static bool io_wait(int fd, short events);
template <typename F>
static ssize_t io_blocking(int fd, short events, F call) {
  ssize_t r = call();
#ifdef __EMSCRIPTEN__
  while (r < 0 && errno == EAGAIN && io_wait(fd, events)) r = call();
#endif
  return r;
}
static ssize_t io_read(int fd, void *b, size_t n) {
  shared_before_read(fd);
  return io_blocking(fd, POLLIN, [&] { return read(fd, b, n); });
}
static ssize_t io_pread(int fd, void *b, size_t n, off_t o) { return shared_before_read(fd), pread(fd, b, n, o); }
// Where n bytes just written without an offset of their own went: they end at the file's position.
static uint64_t io_end(int fd, ssize_t n) { return (uint64_t) (lseek(fd, 0, SEEK_CUR) - n); }
static ssize_t io_write(int fd, const void *b, size_t n) {
  ssize_t r = io_blocking(fd, POLLOUT, [&] { return write(fd, b, n); });
  if (r > 0 && shared_count.load(std::memory_order_acquire)) {
    int e = errno;
    off_t end = lseek(fd, 0, SEEK_CUR);
    if (end >= r) shared_written(fd, (const uint8_t *) b, r, io_end(fd, r));
    errno = e;
  }
  return r;
}
static ssize_t io_pwrite(int fd, const void *b, size_t n, off_t o) {
  ssize_t r = pwrite(fd, b, n, o);
  if (r > 0) shared_written(fd, (const uint8_t *) b, r, (uint64_t) o);
  return r;
}
static int io_ftruncate(int fd, off_t n) {
  int r = ftruncate(fd, n);
  if (!r) shared_truncated(fd);
  return r;
}
