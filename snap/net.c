// The network a page does not have, as a machine that is offline rather than one that is broken.
//
// Emscripten has no socketpair (ENOSYS), and java.net's socket classes make one while they initialise:
// the first Socket, SSLContext or HttpURLConnection then ended in a NoClassDefFoundError, an Error no
// program catches, where a JVM without a network throws an IOException that programs do handle.
// Its connect() opens a WebSocket to the address instead, which nothing listens to as TCP.
#include <errno.h>
#include <stdint.h>
#include <sys/socket.h>
#include <unistd.h>

// The JDK wants one descriptor that reads as closed (UnixDispatcher: it keeps an end and closes the
// other), so a pipe does. One way only: what is written to fd[1] is read from fd[0].
int __syscall_socketpair(int domain, int type, int protocol, intptr_t fds, int u1, int u2) {
  return pipe((int*)fds) ? -errno : 0;
}

int __syscall_connect(int fd, intptr_t addr, size_t len, int u1, int u2, int u3) {
  return ((const struct sockaddr*)addr)->sa_family == AF_UNIX ? -ECONNREFUSED : -ENETUNREACH;
}
