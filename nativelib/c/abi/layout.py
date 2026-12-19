#!/usr/bin/env python3
"""The bionic ABI a translated library expects, against the wasm32 libc (Emscripten's musl) that answers
it: sizes, field offsets and constants, printed by a C program compiled on both sides.

    layout.py gen OUT_DIR          writes OUT_DIR/layout.c (compile it with the NDK for arm64, and with emcc)
    layout.py header A64.txt OUT   arm64's values as abi_arm64.h (A64_SIZEOF_x, A64_OFF_x_f, A64_<CONST>)
    layout.py diff A64.txt WASM.txt  what differs

Each line the program prints is "name value" (or "name absent" for a constant one side lacks).
"""
import sys

HEADERS = """#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <grp.h>
#include <ifaddrs.h>
#include <langinfo.h>
#include <limits.h>
#include <link.h>
#include <locale.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <regex.h>
#include <sched.h>
#include <search.h>
#include <semaphore.h>
#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <sys/uio.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include <wchar.h>
#include <wctype.h>
"""

TYPES = ["char", "short", "int", "long", "long long", "void *", "size_t", "ssize_t", "off_t", "time_t",
         "wchar_t", "wint_t", "mbstate_t", "locale_t", "pthread_t", "pthread_key_t", "pthread_once_t",
         "pthread_mutex_t", "pthread_mutexattr_t", "pthread_cond_t", "pthread_condattr_t", "pthread_rwlock_t",
         "pthread_rwlockattr_t", "sigset_t", "jmp_buf", "float", "double", "long double", "clock_t",
         "dev_t", "ino_t", "mode_t", "nlink_t", "uid_t", "blksize_t", "blkcnt_t", "fsblkcnt_t",
         "fsfilcnt_t", "fpos_t", "sem_t", "fd_set", "cpu_set_t", "regex_t", "regmatch_t", "regoff_t", "siginfo_t",
         "stack_t", "Dl_info", "nfds_t", "socklen_t", "sa_family_t", "rlim_t", "VISIT"]

STRUCTS = {
    "stat": ["st_dev", "st_ino", "st_mode", "st_nlink", "st_uid", "st_gid", "st_rdev", "st_size",
             "st_blksize", "st_blocks", "st_atim", "st_mtim", "st_ctim"],
    "statvfs": ["f_bsize", "f_frsize", "f_blocks", "f_bfree", "f_bavail", "f_files", "f_ffree", "f_favail",
                "f_fsid", "f_flag", "f_namemax"],
    "dirent": ["d_ino", "d_off", "d_reclen", "d_type", "d_name"],
    "timespec": ["tv_sec", "tv_nsec"],
    "timeval": ["tv_sec", "tv_usec"],
    "tm": ["tm_sec", "tm_min", "tm_hour", "tm_mday", "tm_mon", "tm_year", "tm_wday", "tm_yday", "tm_isdst",
           "tm_gmtoff", "tm_zone"],
    "lconv": ["decimal_point", "thousands_sep", "grouping", "int_curr_symbol", "currency_symbol",
              "mon_decimal_point", "mon_thousands_sep", "mon_grouping", "positive_sign", "negative_sign",
              "int_frac_digits", "frac_digits", "p_cs_precedes", "p_sep_by_space", "n_cs_precedes",
              "n_sep_by_space", "p_sign_posn", "n_sign_posn", "int_p_cs_precedes", "int_p_sep_by_space",
              "int_n_cs_precedes", "int_n_sep_by_space", "int_p_sign_posn", "int_n_sign_posn"],
    "dl_phdr_info": ["dlpi_addr", "dlpi_name", "dlpi_phdr", "dlpi_phnum", "dlpi_adds", "dlpi_subs",
                     "dlpi_tls_modid", "dlpi_tls_data"],
    "iovec": ["iov_base", "iov_len"],
    "sigaction": ["sa_handler", "sa_mask", "sa_flags"],
    "passwd": ["pw_name", "pw_passwd", "pw_uid", "pw_gid", "pw_gecos", "pw_dir", "pw_shell"],
    "group": ["gr_name", "gr_passwd", "gr_gid", "gr_mem"],
    "utsname": ["sysname", "nodename", "release", "version", "machine"],
    "rlimit": ["rlim_cur", "rlim_max"],
    "rusage": ["ru_utime", "ru_stime", "ru_maxrss", "ru_nivcsw"],
    "tms": ["tms_utime", "tms_stime", "tms_cutime", "tms_cstime"],
    "utimbuf": ["actime", "modtime"],
    "itimerval": ["it_interval", "it_value"],
    "pollfd": ["fd", "events", "revents"],
    "sockaddr_in": ["sin_family", "sin_port", "sin_addr"],
    "sockaddr_in6": ["sin6_family", "sin6_port", "sin6_flowinfo", "sin6_addr", "sin6_scope_id"],
    "sockaddr_un": ["sun_family", "sun_path"],
    "sockaddr_storage": ["ss_family"],
    "addrinfo": ["ai_flags", "ai_family", "ai_socktype", "ai_protocol", "ai_addrlen", "ai_addr", "ai_canonname",
                 "ai_next"],
    "msghdr": ["msg_name", "msg_namelen", "msg_iov", "msg_iovlen", "msg_control", "msg_controllen", "msg_flags"],
    "cmsghdr": ["cmsg_len", "cmsg_level", "cmsg_type"],
    "linger": ["l_onoff", "l_linger"],
    "hostent": ["h_name", "h_aliases", "h_addrtype", "h_length", "h_addr_list"],
    "servent": ["s_name", "s_aliases", "s_port", "s_proto"],
    "ifaddrs": ["ifa_next", "ifa_name", "ifa_flags", "ifa_addr"],
    "sched_param": ["sched_priority"],
    "flock": ["l_type", "l_whence", "l_start", "l_len", "l_pid"],
}

CONSTS = """O_RDONLY O_WRONLY O_RDWR O_CREAT O_EXCL O_NOCTTY O_TRUNC O_APPEND O_NONBLOCK O_DSYNC O_SYNC O_RSYNC
O_DIRECTORY O_NOFOLLOW O_CLOEXEC O_DIRECT O_LARGEFILE O_NOATIME O_PATH O_TMPFILE O_ACCMODE
AT_FDCWD AT_SYMLINK_NOFOLLOW AT_REMOVEDIR AT_SYMLINK_FOLLOW AT_EMPTY_PATH AT_EACCESS
UTIME_NOW UTIME_OMIT
S_IFMT S_IFDIR S_IFREG S_IFLNK S_IFCHR S_IFBLK S_IFIFO S_IFSOCK
DT_UNKNOWN DT_FIFO DT_CHR DT_DIR DT_BLK DT_REG DT_LNK DT_SOCK
SEEK_SET SEEK_CUR SEEK_END EOF BUFSIZ FILENAME_MAX L_tmpnam TMP_MAX
F_DUPFD F_GETFD F_SETFD F_GETFL F_SETFL F_GETLK F_SETLK F_SETLKW F_DUPFD_CLOEXEC FD_CLOEXEC
CLOCK_REALTIME CLOCK_MONOTONIC CLOCK_PROCESS_CPUTIME_ID CLOCK_THREAD_CPUTIME_ID CLOCK_MONOTONIC_RAW
CLOCK_REALTIME_COARSE CLOCK_MONOTONIC_COARSE CLOCK_BOOTTIME TIMER_ABSTIME CLOCKS_PER_SEC
_SC_ARG_MAX _SC_CHILD_MAX _SC_CLK_TCK _SC_NGROUPS_MAX _SC_OPEN_MAX _SC_PAGESIZE _SC_PAGE_SIZE
_SC_NPROCESSORS_CONF _SC_NPROCESSORS_ONLN _SC_PHYS_PAGES _SC_AVPHYS_PAGES _SC_LINE_MAX _SC_GETPW_R_SIZE_MAX
_SC_GETGR_R_SIZE_MAX _SC_THREAD_STACK_MIN _SC_IOV_MAX _SC_HOST_NAME_MAX _SC_SYMLOOP_MAX
_PC_LINK_MAX _PC_MAX_CANON _PC_MAX_INPUT _PC_NAME_MAX _PC_PATH_MAX _PC_PIPE_BUF _PC_FILESIZEBITS
PATH_MAX NAME_MAX PIPE_BUF MB_LEN_MAX IOV_MAX
PTHREAD_MUTEX_NORMAL PTHREAD_MUTEX_RECURSIVE PTHREAD_MUTEX_ERRORCHECK PTHREAD_MUTEX_DEFAULT
PTHREAD_CREATE_JOINABLE PTHREAD_CREATE_DETACHED PTHREAD_PROCESS_PRIVATE PTHREAD_PROCESS_SHARED
PTHREAD_KEYS_MAX
LC_CTYPE LC_NUMERIC LC_TIME LC_COLLATE LC_MONETARY LC_MESSAGES LC_ALL
LC_CTYPE_MASK LC_NUMERIC_MASK LC_TIME_MASK LC_COLLATE_MASK LC_MONETARY_MASK LC_MESSAGES_MASK LC_ALL_MASK
LOG_EMERG LOG_ALERT LOG_CRIT LOG_ERR LOG_WARNING LOG_NOTICE LOG_INFO LOG_DEBUG LOG_PID LOG_CONS LOG_NDELAY
LOG_USER LOG_LOCAL0
ST_RDONLY ST_NOSUID
FIONREAD FIONBIO TIOCGWINSZ
SIGHUP SIGINT SIGQUIT SIGILL SIGTRAP SIGABRT SIGBUS SIGFPE SIGKILL SIGUSR1 SIGSEGV SIGUSR2 SIGPIPE SIGALRM
SIGTERM SIGCHLD SIGCONT SIGSTOP SIGTSTP SIG_BLOCK SIG_UNBLOCK SIG_SETMASK
WEOF
SIGSYS SIGTTIN SIGTTOU SIGURG SIGXCPU SIGXFSZ SIGVTALRM SIGPROF SIGWINCH SIGIO SIGPWR
SA_NOCLDSTOP SA_NOCLDWAIT SA_SIGINFO SA_ONSTACK SA_RESTART SA_NODEFER SA_RESETHAND SS_ONSTACK SS_DISABLE
AF_UNSPEC AF_UNIX AF_INET AF_INET6 SOCK_STREAM SOCK_DGRAM SOCK_RAW SOCK_SEQPACKET SOCK_CLOEXEC SOCK_NONBLOCK
SOL_SOCKET SO_DEBUG SO_REUSEADDR SO_TYPE SO_ERROR SO_DONTROUTE SO_BROADCAST SO_SNDBUF SO_RCVBUF SO_KEEPALIVE
SO_OOBINLINE SO_LINGER SO_REUSEPORT SO_RCVLOWAT SO_SNDLOWAT SO_RCVTIMEO SO_SNDTIMEO SO_ACCEPTCONN SO_PEERCRED
IPPROTO_IP IPPROTO_ICMP IPPROTO_TCP IPPROTO_UDP IPPROTO_IPV6 TCP_NODELAY IPV6_V6ONLY SOMAXCONN
MSG_OOB MSG_PEEK MSG_DONTROUTE MSG_CTRUNC MSG_TRUNC MSG_DONTWAIT MSG_EOR MSG_WAITALL MSG_NOSIGNAL MSG_CMSG_CLOEXEC
SHUT_RD SHUT_WR SHUT_RDWR
AI_PASSIVE AI_CANONNAME AI_NUMERICHOST AI_NUMERICSERV AI_V4MAPPED AI_ALL AI_ADDRCONFIG
NI_NOFQDN NI_NUMERICHOST NI_NAMEREQD NI_NUMERICSERV NI_DGRAM
EAI_AGAIN EAI_BADFLAGS EAI_FAIL EAI_FAMILY EAI_MEMORY EAI_NODATA EAI_NONAME EAI_SERVICE EAI_SOCKTYPE EAI_SYSTEM
EAI_OVERFLOW
POLLIN POLLPRI POLLOUT POLLERR POLLHUP POLLNVAL POLLRDNORM POLLWRNORM POLLRDBAND POLLWRBAND FD_SETSIZE
PROT_NONE PROT_READ PROT_WRITE PROT_EXEC MAP_SHARED MAP_PRIVATE MAP_FIXED MAP_ANONYMOUS MAP_NORESERVE MAP_STACK
MADV_NORMAL MADV_RANDOM MADV_SEQUENTIAL MADV_WILLNEED MADV_DONTNEED MADV_FREE MADV_HUGEPAGE MADV_NOHUGEPAGE
LOCK_SH LOCK_EX LOCK_NB LOCK_UN F_LOCK F_TLOCK F_ULOCK F_TEST F_RDLCK F_WRLCK F_UNLCK
SCHED_OTHER SCHED_FIFO SCHED_RR CPU_SETSIZE
RLIMIT_CPU RLIMIT_FSIZE RLIMIT_DATA RLIMIT_STACK RLIMIT_CORE RLIMIT_RSS RLIMIT_NPROC RLIMIT_NOFILE RLIMIT_MEMLOCK
RLIMIT_AS RUSAGE_SELF RUSAGE_CHILDREN PRIO_PROCESS PRIO_PGRP PRIO_USER WNOHANG WUNTRACED
REG_EXTENDED REG_ICASE REG_NOSUB REG_NEWLINE REG_NOTBOL REG_NOTEOL REG_NOMATCH REG_BADPAT REG_ECOLLATE REG_ECTYPE
REG_EESCAPE REG_ESUBREG REG_EBRACK REG_EPAREN REG_EBRACE REG_BADBR REG_ERANGE REG_ESPACE REG_BADRPT
FNM_NOMATCH FNM_NOESCAPE FNM_PATHNAME FNM_PERIOD FNM_LEADING_DIR FNM_CASEFOLD
CODESET RADIXCHAR THOUSEP D_T_FMT D_FMT T_FMT T_FMT_AMPM AM_STR PM_STR DAY_1 ABDAY_1 MON_1 ABMON_1 YESEXPR NOEXPR
CRNCYSTR ERA
POSIX_FADV_NORMAL POSIX_FADV_RANDOM POSIX_FADV_SEQUENTIAL POSIX_FADV_WILLNEED POSIX_FADV_DONTNEED POSIX_FADV_NOREUSE
RTLD_LAZY RTLD_NOW RTLD_GLOBAL RTLD_LOCAL RTLD_NOLOAD""".split()

# Enumerators on one side or both: no #ifdef for them.
ENUMS = {"MSG_OOB", "SHUT_RD", "SHUT_WR", "SHUT_RDWR"}

ERRNO = """EPERM ENOENT ESRCH EINTR EIO ENXIO E2BIG ENOEXEC EBADF ECHILD EAGAIN ENOMEM EACCES EFAULT ENOTBLK EBUSY
EEXIST EXDEV ENODEV ENOTDIR EISDIR EINVAL ENFILE EMFILE ENOTTY ETXTBSY EFBIG ENOSPC ESPIPE EROFS EMLINK EPIPE
EDOM ERANGE EDEADLK ENAMETOOLONG ENOLCK ENOSYS ENOTEMPTY ELOOP EWOULDBLOCK ENOMSG EIDRM ENOSTR ENODATA ETIME
ENOSR EREMOTE ENOLINK EPROTO EMULTIHOP EBADMSG EOVERFLOW EILSEQ EUSERS ENOTSOCK EDESTADDRREQ EMSGSIZE
EPROTOTYPE ENOPROTOOPT EPROTONOSUPPORT ESOCKTNOSUPPORT EOPNOTSUPP ENOTSUP EPFNOSUPPORT EAFNOSUPPORT EADDRINUSE
EADDRNOTAVAIL ENETDOWN ENETUNREACH ENETRESET ECONNABORTED ECONNRESET ENOBUFS EISCONN ENOTCONN ESHUTDOWN
ETOOMANYREFS ETIMEDOUT ECONNREFUSED EHOSTDOWN EHOSTUNREACH EALREADY EINPROGRESS ESTALE EDQUOT ECANCELED
EOWNERDEAD ENOTRECOVERABLE""".split()


def ident(s):
    return s.replace(" ", "_").replace("*", "p")


def gen(out_dir):
    c = [HEADERS, "#define S(t) printf(\"sizeof_%s %zu\\n\", #t, sizeof(t))",
         "#define O(t, f) printf(\"off_%s_%s %zu %zu\\n\", #t, #f, offsetof(struct t, f), sizeof(((struct t *)0)->f))",
         "#define K(k) printf(\"%s %lld\\n\", #k, (long long)(k))", "#define A(k) printf(\"%s absent\\n\", #k)",
         "int main(void) {"]
    for t in TYPES:
        c.append('  printf("sizeof_%s %%zu\\n", sizeof(%s));' % (ident(t), t))
        c.append('  printf("alignof_%s %%zu\\n", _Alignof(%s));' % (ident(t), t))
    for s, fields in STRUCTS.items():
        c.append('  printf("sizeof_struct_%s %%zu\\n", sizeof(struct %s));' % (s, s))
        c += ["  O(%s, %s);" % (s, f) for f in fields]
    for k in CONSTS + ERRNO:
        c += ["  K(%s);" % k] if k in ENUMS else ["#ifdef %s" % k, "  K(%s);" % k, "#else", "  A(%s);" % k, "#endif"]
    c += ["  return 0;", "}"]
    open(out_dir + "/layout.c", "w").write("\n".join(c) + "\n")


def load(p):
    return dict(l.split(None, 1) for l in open(p).read().splitlines() if l.strip())


def header(a64, out):
    v = load(a64)
    h = ["// Generated by nativelib/c/abi/layout.py from bionic's headers (NDK, arm64): do not edit.",
         "#pragma once"]
    for k, x in sorted(v.items()):
        if x == "absent":
            continue
        if k.startswith("off_"):
            off, size = x.split()
            h.append("#define A64_OFF_%s %s" % (k[4:], off))
            h.append("#define A64_SZ_%s %s" % (k[4:], size))
        elif k.startswith(("sizeof_", "alignof_")):
            h.append("#define A64_%s %s" % (k.upper(), x))
        else:
            h.append("#define A64_%s %s" % (k, x))
    open(out, "w").write("\n".join(h) + "\n")


def diff(a64, wasm):
    a, w = load(a64), load(wasm)
    same = 0
    for k in sorted(set(a) | set(w), key=lambda k: (k.split("_")[0], k)):
        if a.get(k) == w.get(k):
            same += 1
        else:
            print("%-44s arm64 %-14s wasm32 %s" % (k, a.get(k, "-"), w.get(k, "-")))
    print("(%d equal)" % same)


if __name__ == "__main__":
    {"gen": gen, "header": header, "diff": diff}[sys.argv[1]](*sys.argv[2:])
