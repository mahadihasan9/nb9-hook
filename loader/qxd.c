// SPDX-License-Identifier: MIT
/*
 * qxd.c - tiny freestanding helper for the QX ABI.
 *
 * The QX client does not know the driver's device name.  It scans
 * /proc/<pid>/exe for "/data/[a-z]{6} (deleted)", reads that process'
 * /proc/<pid>/fd/3 to learn the major/minor pair, mknods the node and then
 * talks to it.  This helper reproduces that contract:
 *
 *   1. the installer copies qxd to /data/<six lowercase letters>,
 *   2. runs it with the real /dev node as argv[1],
 *   3. unlinks the file, keeping the inode alive through the running process,
 *   4. qxd makes the device fd 3 and sleeps forever.
 *
 * Build with the same flags as loader.c.
 */
#include <stdint.h>
#include <stddef.h>

#define SYS_close   57
#define SYS_openat  56
#define SYS_dup3    24
#define SYS_nanosleep 101
#define SYS_exit    93

#define AT_FDCWD    (-100)
#define O_RDWR      02

static long sc6(long n, long a, long b, long c, long d, long e, long f)
{
	register long x8 asm("x8") = n;
	register long x0 asm("x0") = a;
	register long x1 asm("x1") = b;
	register long x2 asm("x2") = c;
	register long x3 asm("x3") = d;
	register long x4 asm("x4") = e;
	register long x5 asm("x5") = f;

	asm volatile("svc #0"
		     : "+r"(x0)
		     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
		     : "memory");
	return x0;
}

static void sys_exit(int code)
{
	sc6(SYS_exit, code, 0, 0, 0, 0, 0);
	for (;;)
		;
}

static void sleep_forever(void)
{
	struct {
		long tv_sec;
		long tv_nsec;
	} ts;

	for (;;) {
		ts.tv_sec = 3600;
		ts.tv_nsec = 0;
		sc6(SYS_nanosleep, (long)&ts, 0, 0, 0, 0, 0);
	}
}

__attribute__((used)) static void qxd_main(unsigned long *sp)
{
	int argc = (int)sp[0];
	char **argv = (char **)(sp + 1);
	const char *path;
	long fd;

	if (argc < 2)
		sys_exit(2);

	path = argv[1];
	/* set the device open, then move it to fd 3 exactly like the
	 * vendor helper does. */
	fd = sc6(SYS_openat, AT_FDCWD, (long)path, O_RDWR, 0, 0, 0);
	if (fd < 0)
		sys_exit(1);

	if (fd != 3) {
		sc6(SYS_dup3, fd, 3, 0, 0, 0, 0);
		sc6(SYS_close, fd, 0, 0, 0, 0, 0);
	}

	/* Keep fd 3; drop stdio so the parent shell is not held open. */
	sc6(SYS_close, 0, 0, 0, 0, 0, 0);
	sc6(SYS_close, 1, 0, 0, 0, 0, 0);
	sc6(SYS_close, 2, 0, 0, 0, 0, 0);

	sleep_forever();
}

__attribute__((naked, noreturn)) void _start(void)
{
	asm volatile(
		"mov x0, sp\n"
		"bl  qxd_main\n"
		"brk #0\n");
}
