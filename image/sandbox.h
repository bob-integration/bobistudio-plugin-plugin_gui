/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 BOBI SAS, France
 *
 * sandbox.h — confinement of the native plugin interface (bobi_ui_host) and of the display stack it
 * talks to (Xvfb, x11vnc). Same layers as the audio console's plugin host (plugins/audio_console/host/
 * src/sandbox.rs), adapted to what a graphical toolkit cannot do without:
 *
 *   descriptors closed (but 0-2) -> rlimits -> dedicated uid/gid -> no_new_privs -> Landlock (read-only
 *   allow-list, one writable home, no TCP, abstract sockets and signals scoped) -> seccomp.
 *
 * What differs from the audio host, and why (each is a hole the DSP host does not have):
 *   - socket(AF_UNIX) and connect() are ALLOWED: an interface talks to the X server, and pugl / DPF
 *     interfaces open their OWN display connection. Every other socket family is refused (seccomp checks
 *     the domain argument), TCP is refused twice (Landlock net), abstract sockets are scoped (ABI 6).
 *     Landlock (ABI <= 6) does not filter connect() on a pathname unix socket: the interface can reach
 *     any unix socket of the container — there are two, the X server's and x11vnc's, both its own display.
 *   - ONE writable directory (the interface home: LSP writes its configuration there).
 *   - Xvfb and x11vnc are confined by `confine` (uid, no_new_privs, Landlock, seccomp) but keep execve:
 *     Xvfb runs xkbcomp to compile its keymap.
 *
 * A mandatory layer that cannot be set makes the command fail (exit 3, reason on stderr): an interface is
 * never shown with a weaker sandbox in silence.
 */
#ifndef BOBI_UI_SANDBOX_H
#define BOBI_UI_SANDBOX_H
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/landlock.h>
#include <linux/seccomp.h>

#define SB_FDS 2u
#define SB_RLIMIT 4u
#define SB_UID 8u
#define SB_NNP 16u
#define SB_LANDLOCK_FS 32u
#define SB_LANDLOCK_NET 64u
#define SB_SECCOMP 128u
#define SB_LANDLOCK_SCOPE 1024u
#define SB_MANDATORY (SB_FDS | SB_RLIMIT | SB_UID | SB_NNP | SB_LANDLOCK_FS | SB_SECCOMP)

/* Dedicated identities (no /etc/passwd entry needed). The interface and the display stack are apart: the
 * interface cannot signal or ptrace the X server (different uid + seccomp), the X server cannot read the
 * interface's home. */
#define UI_UID 64991
#define DISPLAY_UID 64992

/* Read-only paths an interface needs: libraries, its bundle (under /usr), fonts, the loader cache. */
static const char *const SB_UI_READ[] = {
    "/usr", "/lib", "/lib64", "/etc/fonts", "/etc/ld.so.cache", "/etc/ld.so.conf", "/etc/ld.so.conf.d",
    "/var/cache/fontconfig", "/dev/urandom", "/proc/cpuinfo", "/proc/self", "/sys/devices/system/cpu",
    NULL};
/* The display stack: the same, plus xkb data and the X socket directory (written by Xvfb). */
static const char *const SB_DISPLAY_READ[] = {
    "/usr", "/lib", "/lib64", "/etc/fonts", "/etc/ld.so.cache", "/etc/ld.so.conf", "/etc/ld.so.conf.d",
    "/var/cache/fontconfig", "/dev/urandom", "/proc/cpuinfo", "/proc/self", "/sys/devices/system/cpu",
    "/bin", "/etc/X11", "/var/lib/xkb", NULL};

typedef struct { unsigned layers; int abi; char err[512]; } sb_report;

static void sb_err(sb_report *r, const char *what) {
    size_t n = strlen(r->err);
    snprintf(r->err + n, sizeof r->err - n, "%s%s errno %d", n ? "; " : "", what, errno);
}

static int sb_landlock_abi(void) {
    return (int)syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
}

#ifndef LANDLOCK_ACCESS_FS_REFER
#define LANDLOCK_ACCESS_FS_REFER (1ULL << 13)
#endif
#ifndef LANDLOCK_ACCESS_FS_TRUNCATE
#define LANDLOCK_ACCESS_FS_TRUNCATE (1ULL << 14)
#endif
#ifndef LANDLOCK_ACCESS_FS_IOCTL_DEV
#define LANDLOCK_ACCESS_FS_IOCTL_DEV (1ULL << 15)
#endif
#define SB_FS_ALL_V1 ((1ULL << 13) - 1)
#define SB_FS_READ (LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR)
#define SB_FS_FILE_READ (LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_READ_FILE)

struct sb_ruleset_attr { uint64_t fs, net, scoped; };
struct sb_path_beneath { uint64_t allowed; int32_t parent_fd; } __attribute__((packed));

static int sb_add_path(int rs, const char *p, uint64_t dir_rights, uint64_t handled) {
    int fd = open(p, O_PATH | O_CLOEXEC);
    if (fd < 0) return 0;                          /* absent: nothing to allow */
    struct stat st;
    if (fstat(fd, &st)) { close(fd); return 0; }
    uint64_t file_mask = LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_READ_FILE
                         | LANDLOCK_ACCESS_FS_TRUNCATE | LANDLOCK_ACCESS_FS_IOCTL_DEV;
    struct sb_path_beneath pb = { S_ISDIR(st.st_mode) ? (dir_rights & handled) : (dir_rights & handled & file_mask), fd };
    int r = (int)syscall(SYS_landlock_add_rule, rs, LANDLOCK_RULE_PATH_BENEATH, &pb, 0);
    close(fd);
    return r;
}

/* `rw` : NULL-terminated list of writable directories (created by the caller, owned by the target uid). */
static int sb_landlock(sb_report *r, const char *const *ro, const char *const *rw) {
    int abi = r->abi;
    if (abi < 1) { sb_err(r, "landlock unavailable"); return -1; }
    uint64_t fs = SB_FS_ALL_V1;
    if (abi >= 2) fs |= LANDLOCK_ACCESS_FS_REFER;
    if (abi >= 3) fs |= LANDLOCK_ACCESS_FS_TRUNCATE;
    if (abi >= 5) fs |= LANDLOCK_ACCESS_FS_IOCTL_DEV;
    struct sb_ruleset_attr a = { fs, 0, 0 };
    size_t sz = 8;
    if (abi >= 4) { a.net = 3; sz = 16; }          /* BIND_TCP | CONNECT_TCP: no rule => no TCP at all */
    if (abi >= 6) { a.scoped = 3; sz = 24; }       /* ABSTRACT_UNIX_SOCKET | SIGNAL */
    int rs = (int)syscall(SYS_landlock_create_ruleset, &a, sz, 0);
    if (rs < 0) { sb_err(r, "landlock_create_ruleset"); return -1; }
    for (int i = 0; ro && ro[i]; i++)
        if (sb_add_path(rs, ro[i], SB_FS_READ, fs)) { sb_err(r, ro[i]); close(rs); return -1; }
    if (sb_add_path(rs, "/dev/null", SB_FS_FILE_READ | LANDLOCK_ACCESS_FS_WRITE_FILE, fs)) { sb_err(r, "/dev/null"); close(rs); return -1; }
    for (int i = 0; rw && rw[i]; i++)
        if (rw[i][0] && sb_add_path(rs, rw[i], fs & ~(uint64_t)LANDLOCK_ACCESS_FS_MAKE_BLOCK & ~(uint64_t)LANDLOCK_ACCESS_FS_MAKE_CHAR, fs)) {
            sb_err(r, rw[i]); close(rs); return -1; }
    if (syscall(SYS_landlock_restrict_self, rs, 0)) { sb_err(r, "landlock_restrict_self"); close(rs); return -1; }
    close(rs);
    r->layers |= SB_LANDLOCK_FS;
    if (abi >= 4) r->layers |= SB_LANDLOCK_NET;
    if (abi >= 6) r->layers |= SB_LANDLOCK_SCOPE;
    return 0;
}

/* Never needed by an interface nor by the display stack (x86_64 numbers). EPERM, not a kill: a toolkit that
 * probes a facility gets an error it can handle. */
static const int SB_DENIED_COMMON[] = {
    SYS_ptrace, SYS_process_vm_readv, SYS_process_vm_writev, SYS_kcmp,
    SYS_mount, SYS_umount2, SYS_pivot_root, SYS_chroot, SYS_open_tree, SYS_move_mount, SYS_fsopen,
    SYS_fsconfig, SYS_fsmount, SYS_unshare, SYS_setns, SYS_bpf, SYS_perf_event_open, SYS_userfaultfd,
    SYS_add_key, SYS_request_key, SYS_keyctl, SYS_io_uring_setup, SYS_io_uring_enter, SYS_io_uring_register,
    SYS_init_module, SYS_finit_module, SYS_delete_module, SYS_kexec_load, SYS_kexec_file_load, SYS_reboot,
    SYS_name_to_handle_at, SYS_open_by_handle_at, SYS_acct, SYS_swapon, SYS_swapoff, SYS_uselib,
    SYS_personality, SYS_iopl, SYS_ioperm, -1};
/* Interface only: no new program, no server socket, no identity change. The display stack keeps
 * set*id: the X server drops to its own (real) ids in the child that runs xkbcomp — harmless after the
 * uid change (no capability left) and no_new_privs. */
static const int SB_DENIED_UI[] = { SYS_execve, SYS_execveat, SYS_fork, SYS_vfork, SYS_bind, SYS_listen,
                                    SYS_accept, SYS_accept4, SYS_setuid, SYS_setgid, SYS_setresuid,
                                    SYS_setresgid, SYS_setgroups, SYS_setreuid, SYS_setregid, -1};

#define SB_INS(c, t, f, k) ((struct sock_filter){ (c), (t), (f), (k) })

/* ui = 1: interface (no exec, no fork, unix sockets only, no server). ui = 0: display stack (exec kept for
 * xkbcomp, unix sockets only — Xvfb listens on its unix socket). */
static int sb_seccomp(sb_report *r, int ui) {
    struct sock_filter f[160]; int n = 0;
    enum { L_ALLOW = 150, L_EPERM, L_ENOSYS };
    /* Built with symbolic jumps then resolved: indexes of the 3 returns are appended at the end. */
    int jumps[160]; memset(jumps, -1, sizeof jumps);
    f[n++] = SB_INS(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(struct seccomp_data, arch));
    f[n++] = SB_INS(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, AUDIT_ARCH_X86_64);
    f[n++] = SB_INS(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_KILL_PROCESS);
    f[n++] = SB_INS(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(struct seccomp_data, nr));
    f[n++] = SB_INS(BPF_JMP | BPF_JGE | BPF_K, 0, 1, 0x40000000);   /* x32 ABI */
    f[n++] = SB_INS(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_KILL_PROCESS);
    for (int i = 0; SB_DENIED_COMMON[i] >= 0; i++) { jumps[n] = L_EPERM; f[n++] = SB_INS(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, SB_DENIED_COMMON[i]); }
    if (ui) for (int i = 0; SB_DENIED_UI[i] >= 0; i++) { jumps[n] = L_EPERM; f[n++] = SB_INS(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, SB_DENIED_UI[i]); }
    /* clone3 hides its flags in a struct: ENOSYS makes glibc fall back to clone() (interface only). */
    if (ui) { jumps[n] = L_ENOSYS; f[n++] = SB_INS(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, SYS_clone3); }
    /* socket / socketpair: AF_UNIX only (arg0, low 32 bits). */
    int at_sock = n;
    f[n++] = SB_INS(BPF_JMP | BPF_JEQ | BPF_K, 2, 0, SYS_socket);
    f[n++] = SB_INS(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, SYS_socketpair);
    int skip_sock = n; f[n++] = SB_INS(BPF_JMP | BPF_JA, 0, 0, 0);   /* -> after the socket block */
    f[n++] = SB_INS(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(struct seccomp_data, args[0]));
    jumps[n] = L_ALLOW; f[n++] = SB_INS(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, AF_UNIX);  /* jt patched below */
    jumps[n] = L_EPERM; f[n++] = SB_INS(BPF_JMP | BPF_JA, 0, 0, 0);
    f[skip_sock].k = (unsigned)(n - skip_sock - 1);
    (void)at_sock;
    if (ui) {   /* clone(): threads only */
        f[n++] = SB_INS(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, SYS_clone);
        jumps[n] = L_ALLOW; f[n++] = SB_INS(BPF_JMP | BPF_JA, 0, 0, 0);
        f[n++] = SB_INS(BPF_LD | BPF_W | BPF_ABS, 0, 0, offsetof(struct seccomp_data, args[0]));
        f[n++] = SB_INS(BPF_JMP | BPF_JSET | BPF_K, 1, 0, CLONE_THREAD);
        jumps[n] = L_EPERM; f[n++] = SB_INS(BPF_JMP | BPF_JA, 0, 0, 0);
    }
    int i_allow = n; f[n++] = SB_INS(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ALLOW);
    int i_eperm = n; f[n++] = SB_INS(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | EPERM);
    int i_enosys = n; f[n++] = SB_INS(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | ENOSYS);
    for (int i = 0; i < n; i++) {
        if (jumps[i] < 0) continue;
        int to = jumps[i] == L_ALLOW ? i_allow : jumps[i] == L_EPERM ? i_eperm : i_enosys;
        int off = to - i - 1;
        if (off > 255 && (f[i].code & 0x07) == BPF_JMP && (f[i].code & 0xf0) != BPF_JA) { errno = E2BIG; sb_err(r, "seccomp jump"); return -1; }
        if ((f[i].code & 0xf0) == BPF_JA) f[i].k = (unsigned)off; else f[i].jt = (unsigned char)off;
    }
    struct sock_fprog prog = { (unsigned short)n, f };
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog, 0, 0)) { sb_err(r, "seccomp"); return -1; }
    r->layers |= SB_SECCOMP;
    return 0;
}

/* Apply every layer to the calling process. `keep_fds` = 1 keeps every descriptor (confine: the program
 * about to be executed inherits only what the caller opened, and closes nothing it was given). */
static sb_report sb_apply(uid_t uid, const char *const *ro, const char *const *rw, int ui, int close_fds) {
    sb_report r; memset(&r, 0, sizeof r);
    r.abi = sb_landlock_abi();
    if (!close_fds || syscall(SYS_close_range, 3u, ~0u, 0) == 0) r.layers |= SB_FDS; else sb_err(&r, "close_range");
    struct rlimit core = {0, 0}, nofile = {ui ? 256 : 4096, ui ? 256 : 4096}, as = {4ULL << 30, 4ULL << 30},
                  fsz = {ui ? (8 << 20) : (64 << 20), ui ? (8 << 20) : (64 << 20)};
    if (!setrlimit(RLIMIT_CORE, &core) && !setrlimit(RLIMIT_NOFILE, &nofile) && !setrlimit(RLIMIT_AS, &as)
        && !setrlimit(RLIMIT_FSIZE, &fsz)) r.layers |= SB_RLIMIT; else sb_err(&r, "setrlimit");
    if (geteuid() == 0) {
        if (!setgroups(0, NULL) && !setresgid(uid, uid, uid) && !setresuid(uid, uid, uid) && geteuid() == uid) r.layers |= SB_UID;
        else sb_err(&r, "setresuid");
    } else r.layers |= SB_UID;                     /* already unprivileged */
    prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0);     /* cleared by the credential change: set after it */
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    if (!prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) r.layers |= SB_NNP; else sb_err(&r, "no_new_privs");
    sb_landlock(&r, ro, rw);
    sb_seccomp(&r, ui);
    return r;
}

static int sb_ok(const sb_report *r) { return (r->layers & SB_MANDATORY) == SB_MANDATORY; }

#endif
