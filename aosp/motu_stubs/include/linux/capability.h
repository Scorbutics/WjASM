// motu wasm build: the capability constants libcutils' fs_config tables name. No capabilities exist here.
#pragma once
#include <stdint.h>
#define CAP_LAST_CAP 40
#define CAP_TO_MASK(x) (1u << ((x) & 31))
#define CAP_CHOWN 0
#define CAP_DAC_OVERRIDE 1
#define CAP_DAC_READ_SEARCH 2
#define CAP_FOWNER 3
#define CAP_FSETID 4
#define CAP_KILL 5
#define CAP_SETGID 6
#define CAP_SETUID 7
#define CAP_SETPCAP 8
#define CAP_NET_BIND_SERVICE 10
#define CAP_NET_BROADCAST 11
#define CAP_NET_ADMIN 12
#define CAP_NET_RAW 13
#define CAP_IPC_LOCK 14
#define CAP_SYS_MODULE 16
#define CAP_SYS_RAWIO 17
#define CAP_SYS_CHROOT 18
#define CAP_SYS_PTRACE 19
#define CAP_SYS_ADMIN 21
#define CAP_SYS_BOOT 22
#define CAP_SYS_NICE 23
#define CAP_SYS_RESOURCE 24
#define CAP_SYS_TIME 25
#define CAP_WAKE_ALARM 35
#define CAP_BLOCK_SUSPEND 36
#define CAP_MAC_ADMIN 33
#define CAP_AUDIT_CONTROL 30
#define CAP_SYSLOG 34
#define CAP_SETFCAP 31

// The kernel's capget/capset ABI, declared (never called) by android_util_AssetManager.cpp.
#define _LINUX_CAPABILITY_VERSION_3 0x20080522
typedef struct __user_cap_header_struct { uint32_t version; int pid; } *cap_user_header_t;
typedef struct __user_cap_data_struct { uint32_t effective, permitted, inheritable; } *cap_user_data_t;
