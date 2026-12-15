/*
 * tantraos-confine: the last step into an app's sandbox (PLAN.md M3.4).
 *
 *   tantraos-confine [--rw PATH]... -- COMMAND [ARG]...
 *
 * Runs inside the bubblewrap namespace that tantraos-app-run builds, then
 * execs COMMAND with:
 *   - no_new_privs: no setuid or file capabilities from here on;
 *   - Landlock: everything may be read and executed, but written only under
 *     the --rw paths (the app's data directory, /tmp, its runtime directory,
 *     /dev, and what its access entries allow). The app also cannot signal
 *     or reach abstract sockets of processes outside its sandbox (Landlock
 *     scopes, kernel 6.12+);
 *   - seccomp: system calls an app never needs fail with EPERM (kernel
 *     modules, mounts, kexec, BPF, perf, keyrings, ptrace, clock setting,
 *     io_uring, userfaultfd, new namespaces...).
 * Landlock and seccomp are not undone by exec, so they hold for every
 * process the app starts.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

/* ---- Landlock (defined here so older kernel headers build it too) ---- */
struct ll_ruleset_attr {
	uint64_t handled_access_fs;
	uint64_t handled_access_net;
	uint64_t scoped;
};
struct ll_path_beneath {
	uint64_t allowed_access;
	int32_t parent_fd;
} __attribute__((packed));
#define LL_CREATE_RULESET_VERSION (1U << 0)
#define LL_RULE_PATH_BENEATH 1
#define LL_SCOPE_ABSTRACT_UNIX_SOCKET (1ULL << 0)
#define LL_SCOPE_SIGNAL (1ULL << 1)
#ifndef __NR_landlock_create_ruleset
#define __NR_landlock_create_ruleset 444
#define __NR_landlock_add_rule 445
#define __NR_landlock_restrict_self 446
#endif
/* filesystem rights: bits 0-12 (ABI 1), REFER 13 (ABI 2), TRUNCATE 14 (ABI 3), IOCTL_DEV 15 (ABI 5) */
#define LL_FS_EXECUTE (1ULL << 0)
#define LL_FS_READ_FILE (1ULL << 2)
#define LL_FS_READ_DIR (1ULL << 3)

static uint64_t fs_rights(int abi)
{
	uint64_t r = (1ULL << 13) - 1;
	if (abi >= 2)
		r |= 1ULL << 13;
	if (abi >= 3)
		r |= 1ULL << 14;
	if (abi >= 5)
		r |= 1ULL << 15;
	return r;
}

static void die(const char *what)
{
	fprintf(stderr, "tantraos-confine: %s: %s\n", what, strerror(errno));
	exit(126);
}

static void landlock(char **rw, int nrw)
{
	int abi = syscall(__NR_landlock_create_ruleset, NULL, 0, LL_CREATE_RULESET_VERSION);
	if (abi < 1) { /* no Landlock in this kernel: the namespace still limits what is visible */
		fprintf(stderr, "tantraos-confine: Landlock unavailable, continuing without it\n");
		return;
	}
	uint64_t all = fs_rights(abi);
	struct ll_ruleset_attr attr = { .handled_access_fs = all };
	if (abi >= 6)
		attr.scoped = LL_SCOPE_ABSTRACT_UNIX_SOCKET | LL_SCOPE_SIGNAL;
	size_t size = abi >= 6 ? sizeof(attr) : abi >= 4 ? offsetof(struct ll_ruleset_attr, scoped)
							  : offsetof(struct ll_ruleset_attr, handled_access_net);
	int rs = syscall(__NR_landlock_create_ruleset, &attr, size, 0);
	if (rs < 0)
		die("landlock_create_ruleset");

	struct ll_path_beneath pb = { .allowed_access = LL_FS_EXECUTE | LL_FS_READ_FILE | LL_FS_READ_DIR };
	pb.parent_fd = open("/", O_PATH | O_CLOEXEC);
	if (pb.parent_fd < 0 || syscall(__NR_landlock_add_rule, rs, LL_RULE_PATH_BENEATH, &pb, 0) < 0)
		die("landlock: /");
	close(pb.parent_fd);
	for (int i = 0; i < nrw; i++) {
		pb.allowed_access = all;
		pb.parent_fd = open(rw[i], O_PATH | O_CLOEXEC);
		if (pb.parent_fd < 0) {
			fprintf(stderr, "tantraos-confine: %s: %s (skipped)\n", rw[i], strerror(errno));
			continue;
		}
		if (syscall(__NR_landlock_add_rule, rs, LL_RULE_PATH_BENEATH, &pb, 0) < 0)
			die(rw[i]);
		close(pb.parent_fd);
	}
	if (syscall(__NR_landlock_restrict_self, rs, 0) < 0)
		die("landlock_restrict_self");
	close(rs);
}

/* ---- seccomp ---- */
#if defined(__aarch64__)
#define ARCH AUDIT_ARCH_AARCH64
#elif defined(__x86_64__)
#define ARCH AUDIT_ARCH_X86_64
#elif defined(__arm__) && !defined(__ARMEB__)
#define ARCH AUDIT_ARCH_ARM /* the Galaxy M02 (32-bit kernel and userspace) */
#else
#error "add this architecture's AUDIT_ARCH"
#endif

static const int denied[] = {
	__NR_init_module, __NR_finit_module, __NR_delete_module, __NR_kexec_load,
#ifdef __NR_kexec_file_load
	__NR_kexec_file_load,
#endif
	__NR_mount, __NR_umount2, __NR_pivot_root, __NR_move_mount, __NR_open_tree, __NR_fsopen, __NR_fsmount,
	__NR_fsconfig, __NR_fspick, __NR_unshare, __NR_setns, __NR_swapon, __NR_swapoff,
	__NR_reboot, __NR_acct, __NR_settimeofday, __NR_clock_settime, __NR_clock_adjtime, __NR_adjtimex,
#ifdef __NR_mount_setattr /* 5.12; the M02 builds with 5.4 headers */
	__NR_mount_setattr,
#endif
#ifdef __NR_clock_settime64 /* 32-bit systems: the 64-bit time versions */
	__NR_clock_settime64, __NR_clock_adjtime64,
#endif
	__NR_bpf, __NR_perf_event_open, __NR_keyctl, __NR_add_key, __NR_request_key, __NR_ptrace,
	__NR_process_vm_readv, __NR_process_vm_writev, __NR_userfaultfd, __NR_io_uring_setup,
	__NR_io_uring_enter, __NR_io_uring_register, __NR_open_by_handle_at, __NR_name_to_handle_at,
	__NR_quotactl, __NR_syslog, __NR_vhangup, __NR_personality, __NR_fanotify_init,
#ifdef __NR_quotactl_fd
	__NR_quotactl_fd,
#endif
};
#define NEW_NS_FLAGS (CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWNET | CLONE_NEWUTS | CLONE_NEWIPC | \
		      CLONE_NEWCGROUP)

static void seccomp(void)
{
	enum { NDENY = sizeof(denied) / sizeof(denied[0]) };
	struct sock_filter f[8 + NDENY * 2 + 8];
	int n = 0;
#define S(code, k) (f[n++] = (struct sock_filter)BPF_STMT(code, k))
#define J(code, k, t, e) (f[n++] = (struct sock_filter)BPF_JUMP(code, k, t, e))
	S(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
	J(BPF_JMP | BPF_JEQ | BPF_K, ARCH, 1, 0);
	S(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
	S(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
	for (int i = 0; i < NDENY; i++) {
		J(BPF_JMP | BPF_JEQ | BPF_K, denied[i], 0, 1);
		S(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
	}
	/* clone3 passes its flags in memory, out of the filter's reach: ENOSYS makes
	 * the C library fall back to clone, whose flags are checked below */
	J(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone3, 0, 1);
	S(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS);
	J(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 0, 3);
	S(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0])); /* low 32 bits: flags */
	J(BPF_JMP | BPF_JSET | BPF_K, NEW_NS_FLAGS, 0, 1);
	S(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
	S(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
#undef S
#undef J
	struct sock_fprog prog = { .len = n, .filter = f };
	if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) < 0)
		die("seccomp");
}

int main(int argc, char **argv)
{
	char *rw[32];
	int nrw = 0, i = 1;
	for (; i < argc && strcmp(argv[i], "--"); i++) {
		if (!strcmp(argv[i], "--rw") && i + 1 < argc && nrw < 32)
			rw[nrw++] = argv[++i];
		else {
			fprintf(stderr, "usage: tantraos-confine [--rw PATH]... -- COMMAND [ARG]...\n");
			return 126;
		}
	}
	if (i + 1 >= argc) {
		fprintf(stderr, "usage: tantraos-confine [--rw PATH]... -- COMMAND [ARG]...\n");
		return 126;
	}
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
		die("no_new_privs");
	landlock(rw, nrw);
	seccomp();
	execvp(argv[i + 1], argv + i + 1);
	die(argv[i + 1]);
}
