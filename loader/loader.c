// SPDX-License-Identifier: MIT
/*
 * loader.c - tiny freestanding aarch64 module loader for the NB9/QX drivers.
 *
 * Android kernels keep sys_call_table, init_mm and tasklist_lock unexported,
 * so a normally linked .ko cannot be loaded with plain insmod.  This loader
 * reads /proc/kallsyms, rewrites every undefined symbol of the module to an
 * absolute address of the *running* kernel and then calls the init_module
 * syscall.  The kernel therefore never has to resolve those symbols itself
 * (and the MODVERSIONS CRC check is skipped for them, which is exactly what
 * lets the same .ko run on slightly different vendor builds).
 *
 * The program uses raw Linux syscalls only: no libc, no dynamic linker, so it
 * runs as a plain static aarch64 binary on Android and in Termux.
 *
 * Build:
 *   aarch64-linux-gnu-gcc -static -nostdlib -ffreestanding -fno-stack-protector \
 *       -fno-pie -no-pie -Os -s -o loader loader.c
 *
 * Usage:
 *   loader module.ko              load (patches symbols first)
 *   loader -u nb9                 unload module named "nb9"
 *   loader -f -u nb9              force unload
 *   loader -n module.ko           patch + verify only, do not load
 *   loader -v module.ko           verbose symbol patching
 *   loader --fallback symbols.map module.ko
 *                                 use the bundled map if /proc/kallsyms
 *                                 returns zeroed addresses (kptr_restrict=2)
 */
#include <stdint.h>
#include <stddef.h>

/* ------------------------------------------------------------------ */
/* raw syscalls (aarch64)                                              */
/* ------------------------------------------------------------------ */
#define SYS_ioctl         29
#define SYS_openat        56
#define SYS_close         57
#define SYS_read          63
#define SYS_write         64
#define SYS_exit          93
#define SYS_init_module  105
#define SYS_delete_module 106

#define NB9_OP_HOOK_STATUS 618

#define AT_FDCWD          (-100)
#define O_RDONLY          0
#define O_WRONLY          1
#define O_CREAT           0100
#define O_TRUNC           01000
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

static long sys_open(const char *path, long flags)
{
	return sc6(SYS_openat, AT_FDCWD, (long)path, flags, 0, 0, 0);
}

static long sys_read(long fd, void *buf, unsigned long len)
{
	return sc6(SYS_read, fd, (long)buf, len, 0, 0, 0);
}

static long sys_write(long fd, const void *buf, unsigned long len)
{
	return sc6(SYS_write, fd, (long)buf, len, 0, 0, 0);
}

static void sys_exit(int code)
{
	sc6(SYS_exit, code, 0, 0, 0, 0, 0);
	for (;;)
		;
}

/* ------------------------------------------------------------------ */
/* tiny libc                                                           */
/* ------------------------------------------------------------------ */
static unsigned long slen(const char *s)
{
	unsigned long n = 0;

	while (s && s[n])
		n++;
	return n;
}

static int seq(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (unsigned char)*a - (unsigned char)*b;
}

static int smemcmp(const void *a, const void *b, unsigned long n)
{
	const unsigned char *aa = a;
	const unsigned char *bb = b;

	while (n--) {
		if (*aa != *bb)
			return (int)*aa - (int)*bb;
		aa++;
		bb++;
	}
	return 0;
}


static void *smemset(void *d, int c, unsigned long n)
{
	unsigned char *dd = d;

	while (n--)
		*dd++ = (unsigned char)c;
	return d;
}

static void eputs(const char *s)
{
	if (s)
		sys_write(2, s, slen(s));
}

static void eputc(char c)
{
	sys_write(2, &c, 1);
}

static void eputhex(unsigned long v)
{
	char buf[18];
	int i;
	static const char hex[] = "0123456789abcdef";

	buf[0] = '0';
	buf[1] = 'x';
	for (i = 0; i < 16; i++)
		buf[2 + i] = hex[(v >> (60 - i * 4)) & 0xf];
	sys_write(2, buf, sizeof(buf));
}

static void eputdec(long v)
{
	char buf[24];
	int n = 0;
	unsigned long u = v < 0 ? (unsigned long)(-v) : (unsigned long)v;

	if (v < 0)
		eputc('-');
	do {
		buf[n++] = '0' + (u % 10);
		u /= 10;
	} while (u);
	while (n)
		eputc(buf[--n]);
}

/* ------------------------------------------------------------------ */
/* static storage (BSS, no file size cost)                             */
/* ------------------------------------------------------------------ */
#define MOD_MAX   (32UL * 1024 * 1024)
#define KSYM_MAX  (32UL * 1024 * 1024)
#define MAP_MAX   (4UL * 1024 * 1024)

static unsigned char modbuf[MOD_MAX];
static char ksymbuf[KSYM_MAX];
static char mapbuf[MAP_MAX];
static unsigned long probe_buf[16];

/* ------------------------------------------------------------------ */
/* ELF64 definitions                                                   */
/* ------------------------------------------------------------------ */
#define EI_NIDENT 16
#define ET_REL    1
#define EM_AARCH64 183

#define SHT_SYMTAB 2
#define SHN_UNDEF  0
#define SHN_ABS    0xfff1

/* struct modversion_info { unsigned long crc; char name[56]; } on aarch64
 * (MODULE_NAME_LEN is 64 - sizeof(unsigned long)). */
#define MODVERSIONS_ENTRY_SIZE 64UL
#define STB_GLOBAL 1
#define STB_WEAK   2
#define STT_NOTYPE 0

struct elf64_ehdr {
	unsigned char e_ident[EI_NIDENT];
	uint16_t e_type;
	uint16_t e_machine;
	uint32_t e_version;
	uint64_t e_entry;
	uint64_t e_phoff;
	uint64_t e_shoff;
	uint32_t e_flags;
	uint16_t e_ehsize;
	uint16_t e_phentsize;
	uint16_t e_phnum;
	uint16_t e_shentsize;
	uint16_t e_shnum;
	uint16_t e_shstrndx;
};

struct elf64_shdr {
	uint32_t sh_name;
	uint32_t sh_type;
	uint64_t sh_flags;
	uint64_t sh_addr;
	uint64_t sh_offset;
	uint64_t sh_size;
	uint32_t sh_link;
	uint32_t sh_info;
	uint64_t sh_addralign;
	uint64_t sh_entsize;
};

struct elf64_sym {
	uint32_t st_name;
	unsigned char st_info;
	unsigned char st_other;
	uint16_t st_shndx;
	uint64_t st_value;
	uint64_t st_size;
};

/* ------------------------------------------------------------------ */
/* options                                                             */
/* ------------------------------------------------------------------ */
static int opt_verbose;
static int opt_dry;
static int opt_force;
static int opt_probe;
static const char *opt_unload;
static const char *opt_file;
static const char *opt_sym_path;
static const char *opt_fallback_path;
static const char *opt_out;

/* module_layout CRC of the running kernel, taken from the fallback map. */
static unsigned long modcrc;
static int modcrc_set;

/* ------------------------------------------------------------------ */
/* kallsyms lookup                                                     */
/* ------------------------------------------------------------------ */
static unsigned long ksym_len;

static int load_kallsyms(const char *path)
{
	long fd;
	long n;

	fd = sys_open(path, O_RDONLY);
	if (fd < 0)
		return (int)fd;

	ksym_len = 0;
	while (ksym_len < KSYM_MAX - 1) {
		n = sys_read(fd, ksymbuf + ksym_len,
			     KSYM_MAX - 1 - ksym_len);
		if (n < 0)
			return (int)n;
		if (n == 0)
			break;
		ksym_len += (unsigned long)n;
	}
	ksymbuf[ksym_len] = 0;
	sc6(SYS_close, fd, 0, 0, 0, 0, 0);
	return 0;
}

static unsigned long parse_hex(const char **pp)
{
	const char *p = *pp;
	unsigned long v = 0;

	while (*p == ' ')
		p++;
	for (;;) {
		char c = *p;
		unsigned long d;

		if (c >= '0' && c <= '9')
			d = (unsigned long)(c - '0');
		else if (c >= 'a' && c <= 'f')
			d = (unsigned long)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			d = (unsigned long)(c - 'A' + 10);
		else
			break;
		v = (v << 4) | d;
		p++;
	}
	*pp = p;
	return v;
}

/*
 * Return the address of an exact symbol name.  /proc/kallsyms has the
 * format "ffffffff... T name\n".  Names may be followed by a module
 * designator (" [foo]") which we ignore.
 */
static unsigned long ksym_lookup_buf(const char *buf, unsigned long len,
				     const char *name)
{
	const char *p = buf;
	const char *end = buf + len;
	unsigned long nlen = slen(name);

	while (p < end) {
		const char *line = p;
		const char *q = p;
		unsigned long addr;

		while (q < end && *q != '\n')
			q++;

		/* skip leading spaces */
		while (*line == ' ')
			line++;
		addr = parse_hex(&line);
		if (*line == ' ')
			line++;
		/* type char + space */
		if (*line && line[1] == ' ')
			line += 2;
		else if (*line == ' ')
			line++;

		if (addr && (unsigned long)(q - line) >= nlen &&
		    !smemcmp(line, name, nlen) &&
		    (line[nlen] == '\n' || line[nlen] == ' ' ||
		     line[nlen] == '\t')) {
			return addr;
		}
		p = (q < end) ? q + 1 : q;
	}
	return 0;
}

static unsigned long map_len;

/*
 * Prefer the live kernel (kallsyms or an explicit System.map), then fall back
 * to the small kernel-build-specific map that the installer may provide.  The
 * fallback is what makes the driver loadable when kptr_restrict=2 zeroes every
 * address in /proc/kallsyms.
 */
static unsigned long ksym_lookup(const char *name)
{
	unsigned long addr = ksym_lookup_buf(ksymbuf, ksym_len, name);

	if (!addr && map_len)
		addr = ksym_lookup_buf(mapbuf, map_len, name);
	return addr;
}

/*
 * The fallback map starts with "!" directives generated by mkmap.py.  The
 * only one we need is the module_layout CRC of the kernel the map came from.
 */
static void parse_map_directives(const char *buf, unsigned long len)
{
	const char *p = buf;
	const char *end = buf + len;

	while (p < end) {
		const char *q = p;

		while (q < end && *q != '\n')
			q++;

		if (q - p > 18 && p[0] == '!') {
			const char *r = p + 1;

			while (r < q && (*r == ' ' || *r == '\t'))
				r++;
			if (!smemcmp(r, "module_layout_crc", 17) &&
			    (r[17] == ' ' || r[17] == '\t')) {
				unsigned long v = 0;
				int any = 0;

				r += 17;
				while (r < q && (*r == ' ' || *r == '\t'))
					r++;
				while (r < q) {
					char c = *r;
					unsigned long d;

					if (c >= '0' && c <= '9')
						d = (unsigned long)(c - '0');
					else if (c >= 'a' && c <= 'f')
						d = (unsigned long)(c - 'a' + 10);
					else if (c >= 'A' && c <= 'F')
						d = (unsigned long)(c - 'A' + 10);
					else
						break;
					v = (v << 4) | d;
					any = 1;
					r++;
				}
				if (any) {
					modcrc = v;
					modcrc_set = 1;
				}
			}
		}
		p = (q < end) ? q + 1 : q;
	}
}

/* ------------------------------------------------------------------ */
/* module patching                                                     */
/* ------------------------------------------------------------------ */
struct patch_stats {
	unsigned long total;
	unsigned long patched;
	unsigned long missing;
};

/*
 * CONFIG_MODVERSIONS makes the kernel verify the __versions entry of
 * "module_layout" against its own CRC.  That CRC is a property of the exact
 * kernel build (struct module layout), so a .ko linked against one variant
 * tree fails with -ENOEXEC on another even though every real symbol CRC is
 * irrelevant here (those symbols are resolved through kallsyms and marked
 * SHN_ABS, so they are never checked).  The fallback map carries the correct
 * CRC; use it when present.  Without it, rename the entry: the kernel then
 * accepts the module (warning once) instead of failing.  The section itself
 * must stay, otherwise versindex == 0 would require CONFIG_MODULE_FORCE_LOAD.
 */
static unsigned long patch_module_versions(unsigned char *img,
					   unsigned long len,
					   const struct elf64_ehdr *eh,
					   const struct elf64_shdr *shdr)
{
	const char *shstr;
	unsigned long i, strsz, voff = 0, vsz = 0, n = 0;

	if (eh->e_shstrndx >= eh->e_shnum)
		return 0;
	strsz = shdr[eh->e_shstrndx].sh_size;
	if (shdr[eh->e_shstrndx].sh_offset > len ||
	    strsz > len - shdr[eh->e_shstrndx].sh_offset)
		return 0;
	shstr = (const char *)(img + shdr[eh->e_shstrndx].sh_offset);

	for (i = 0; i < eh->e_shnum; i++) {
		if (shdr[i].sh_name < strsz &&
		    !seq(shstr + shdr[i].sh_name, "__versions")) {
			voff = shdr[i].sh_offset;
			vsz = shdr[i].sh_size;
			break;
		}
	}
	if (!voff || voff > len || vsz > len - voff)
		return 0;

	for (i = 0; i + MODVERSIONS_ENTRY_SIZE <= vsz;
	     i += MODVERSIONS_ENTRY_SIZE) {
		char *name = (char *)(img + voff + i + 8);

		if (seq(name, "module_layout"))
			continue;
		if (modcrc_set) {
			unsigned long v = modcrc;
			int k;

			/* struct modversion_info.crc is an unsigned long. */
			for (k = 0; k < 8; k++)
				name[k - 8] = (char)(v >> (k * 8));
		} else {
			name[0] = '\0';
		}
		n++;
	}
	return n;
}

static int patch_module(unsigned char *img, unsigned long len,
			struct patch_stats *st)
{
	struct elf64_ehdr *eh;
	struct elf64_shdr *sh;
	struct elf64_sym *sym;
	const char *str;
	unsigned long i, symoff = 0, stroff = 0, symcount = 0;

	smemset(st, 0, sizeof(*st));

	if (len < sizeof(*eh))
		return -1;
	eh = (struct elf64_ehdr *)img;
	if (eh->e_ident[0] != 0x7f || eh->e_ident[1] != 'E' ||
	    eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F')
		return -2;
	if (eh->e_ident[4] != 2)	/* ELFCLASS64 */
		return -2;
	if (eh->e_type != ET_REL || eh->e_machine != EM_AARCH64)
		return -2;
	if (!eh->e_shoff || !eh->e_shnum || !eh->e_shentsize)
		return -2;
	if (eh->e_shoff + (uint64_t)eh->e_shnum * eh->e_shentsize > len)
		return -2;

	sh = (struct elf64_shdr *)(img + eh->e_shoff);
	{
		unsigned long vers = patch_module_versions(img, len, eh, sh);

		if (vers && opt_verbose) {
			if (modcrc_set) {
				eputs("loader: module_layout crc = ");
				eputhex(modcrc);
			} else {
				eputs("loader: neutralized module_layout"
				      " version entry");
			}
			eputc('\n');
		}
	}
	for (i = 0; i < eh->e_shnum; i++) {
		if (sh[i].sh_type == SHT_SYMTAB) {
			symoff = sh[i].sh_offset;
			symcount = sh[i].sh_entsize ?
				sh[i].sh_size / sh[i].sh_entsize : 0;
			if (sh[i].sh_link < eh->e_shnum)
				stroff = sh[sh[i].sh_link].sh_offset;
			break;
		}
	}
	if (!symoff || !stroff || !symcount)
		return -3;
	if (symoff + symcount * sizeof(struct elf64_sym) > len)
		return -3;

	sym = (struct elf64_sym *)(img + symoff);
	str = (const char *)(img + stroff);

	for (i = 0; i < symcount; i++) {
		const char *name;
		unsigned char bind;
		unsigned long addr;

		if (sym[i].st_shndx != SHN_UNDEF || !sym[i].st_name)
			continue;

		name = str + sym[i].st_name;
		if (!name[0])
			continue;

		bind = sym[i].st_info >> 4;
		st->total++;

		/* never touch weak symbols: the kernel may legitimately
		 * leave them at zero. */
		if (bind == STB_WEAK)
			continue;

		addr = ksym_lookup(name);
		if (!addr) {
			st->missing++;
			if (opt_verbose) {
				eputs("  unresolved: ");
				eputs(name);
				eputc('\n');
			}
			continue;
		}

		sym[i].st_value = addr;
		sym[i].st_shndx = SHN_ABS;
		sym[i].st_info = (STB_GLOBAL << 4) | STT_NOTYPE;
		sym[i].st_other = 0;
		st->patched++;

		if (opt_verbose) {
			eputs("  ");
			eputs(name);
			eputs(" = ");
			eputhex(addr);
			eputc('\n');
		}
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* file helpers                                                        */
/* ------------------------------------------------------------------ */
static long read_file(const char *path, unsigned char *buf, unsigned long max){
	long fd, n;
	unsigned long off = 0;

	fd = sys_open(path, O_RDONLY);
	if (fd < 0)
		return fd;
	for (;;) {
		if (off >= max)
			break;
		n = sys_read(fd, buf + off, max - off);
		if (n < 0) {
			sc6(SYS_close, fd, 0, 0, 0, 0, 0);
			return n;
		}
		if (n == 0)
			break;
		off += (unsigned long)n;
	}
	sc6(SYS_close, fd, 0, 0, 0, 0, 0);
	return (long)off;
}

static long write_file(const char *path, const unsigned char *buf,
		       unsigned long len)
{
	long fd, n;
	unsigned long off = 0;

	fd = sc6(SYS_openat, AT_FDCWD, (long)path,
		 O_WRONLY | O_CREAT | O_TRUNC, 0644, 0, 0);
	if (fd < 0)
		return fd;
	while (off < len) {
		n = sc6(SYS_write, fd, (long)(buf + off), len - off, 0, 0, 0);
		if (n < 0) {
			sc6(SYS_close, fd, 0, 0, 0, 0, 0);
			return n;
		}
		if (!n)
			break;
		off += (unsigned long)n;
	}
	sc6(SYS_close, fd, 0, 0, 0, 0, 0);
	return (long)off;
}

/* ------------------------------------------------------------------ */
/* entry                                                               */
/* ------------------------------------------------------------------ */
__attribute__((used)) static void loader_main(unsigned long *sp)
{
	int argc, i;
	long ret;
	long flen;

	argc = (int)sp[0];
	char **argv = (char **)(sp + 1);

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (!seq(a, "-u") || !seq(a, "--unload")) {
			if (++i < argc)
				opt_unload = argv[i];
		} else if (!seq(a, "-n") || !seq(a, "--dry-run")) {
			opt_dry = 1;
		} else if (!seq(a, "-p") || !seq(a, "--probe-rt")) {
			opt_probe = 1;
		} else if (!seq(a, "-f") || !seq(a, "--force")) {
			opt_force = 1;
		} else if (!seq(a, "-v") || !seq(a, "--verbose")) {
			opt_verbose = 1;
		} else if (!seq(a, "--symmap")) {
			if (++i < argc)
				opt_sym_path = argv[i];
		} else if (!seq(a, "--fallback")) {
			if (++i < argc)
				opt_fallback_path = argv[i];
		} else if (!seq(a, "-o") || !seq(a, "--output")) {
			if (++i < argc)
				opt_out = argv[i];
		} else if (a[0] != '-') {
			opt_file = a;
		} else {
			eputs("loader: unknown option ");
			eputs(a);
			eputc('\n');
			sys_exit(2);
		}
	}

	if (opt_probe) {
		/* The RT/NB9 driver answers HOOK_STATUS on any fd.  A built-in
		 * copy (or an already loaded one) makes this succeed even when
		 * no module file is available.  Open /dev/null so a closed
		 * stdin cannot turn a real driver into a false negative. */
		long fd = sys_open("/dev/null", O_RDONLY);

		if (fd < 0)
			fd = 0;
		smemset(probe_buf, 0, sizeof(probe_buf));
		ret = sc6(SYS_ioctl, fd, NB9_OP_HOOK_STATUS,
			  (long)probe_buf, 0, 0, 0);
		if (fd > 2)
			sc6(SYS_close, fd, 0, 0, 0, 0, 0);
		sys_exit(ret == 0 ? 0 : 1);
	}

	if (opt_unload) {
		/* O_NONBLOCK (0x800) so a busy module returns EBUSY instead of
		 * blocking rmmod forever; O_TRUNC (0x200) only with -f. */
		ret = sc6(SYS_delete_module, (long)opt_unload,
			  0x800 | (opt_force ? 0x200 : 0), 0, 0, 0, 0);
		if (ret < 0) {
			eputs("loader: delete_module(");
			eputs(opt_unload);
			eputs(") failed: ");
			eputdec(-ret);
			eputc('\n');
			sys_exit(1);
		}
		eputs("loader: unloaded ");
		eputs(opt_unload);
		eputc('\n');
		sys_exit(0);
	}

	if (!opt_file) {
		eputs("usage: loader [-v] [-n] [-o OUT.ko] module.ko\n"
		      "       loader [-f] -u NAME\n"
		      "       loader -p            (RT driver already active?)\n");
		sys_exit(2);
	}

	ret = load_kallsyms(opt_sym_path ? opt_sym_path : "/proc/kallsyms");
	if (ret < 0) {
		eputs("loader: cannot read kallsyms: ");
		eputdec(-ret);
		eputc('\n');
		sys_exit(1);
	}
	if (!ksym_len) {
		eputs("loader: kallsyms is empty\n");
		sys_exit(1);
	}
	if (opt_verbose) {
		eputs("loader: kallsyms bytes: ");
		eputdec((long)ksym_len);
		eputc('\n');
	}

	if (opt_fallback_path) {
		ret = read_file(opt_fallback_path, (unsigned char *)mapbuf,
				MAP_MAX);
		if (ret > 0) {
			map_len = (unsigned long)ret;
			parse_map_directives(mapbuf, map_len);
			if (opt_verbose) {
				eputs("loader: fallback map bytes: ");
				eputdec((long)map_len);
				eputc('\n');
				if (modcrc_set) {
					eputs("loader: module_layout crc = ");
					eputhex(modcrc);
					eputc('\n');
				}
			}
		} else if (opt_verbose) {
			eputs("loader: fallback map unavailable: ");
			eputs(opt_fallback_path);
			eputc('\n');
		}
	}

	flen = read_file(opt_file, modbuf, MOD_MAX);
	if (flen < 0) {
		eputs("loader: cannot read ");
		eputs(opt_file);
		eputs(": ");
		eputdec(-flen);
		eputc('\n');
		sys_exit(1);
	}

	{
		struct patch_stats st;

		ret = patch_module(modbuf, (unsigned long)flen, &st);
		if (ret) {
			eputs("loader: not a usable aarch64 .ko (");
			eputdec(ret);
			eputs(")\n");
			sys_exit(1);
		}
		eputs("loader: symbols patched=");
		eputdec((long)st.patched);
		eputs("/");
		eputdec((long)st.total);
		eputs(" missing=");
		eputdec((long)st.missing);
		eputc('\n');

		if (st.missing && !st.patched) {
			eputs("loader: kallsyms addresses look hidden (all zero).\n"
			      "loader: as root run: "
			      "echo 0 > /proc/sys/kernel/kptr_restrict\n");
		} else if (st.missing) {
			eputs("loader: note: some symbols were not found in "
			      "kallsyms; the kernel will try to resolve them\n");
		}

		if (opt_dry) {
			eputs("loader: dry run, not loading\n");
			sys_exit(0);
		}

		/* An unresolved import would be looked up by the kernel at
		 * load time.  That works for exported symbols, but the ones
		 * this loader exists for (sys_call_table, init_mm,
		 * tasklist_lock) are not exported, so a partial patch only
		 * produces a confusing init_module failure.  Refuse unless
		 * the user explicitly forces it. */
		if (st.missing && !opt_force) {
			eputs("loader: refusing to load with unresolved symbols"
			      " (use -f to try anyway)\n");
			sys_exit(1);
		}

		if (opt_verbose) {
			eputs("loader: image bytes: ");
			eputdec(flen);
			eputc('\n');
		}

		if (opt_out) {
			ret = write_file(opt_out, modbuf, (unsigned long)flen);
			if (ret < 0 || (unsigned long)ret != (unsigned long)flen) {
				eputs("loader: cannot write ");
				eputs(opt_out);
				eputs(": ");
				eputdec(ret < 0 ? -ret : ret);
				eputc('\n');
				sys_exit(1);
			}
			eputs("loader: wrote ");
			eputs(opt_out);
			eputc('\n');
			sys_exit(0);
		}

		ret = sc6(SYS_init_module, (long)modbuf,
			  (long)flen, (long)"", 0, 0, 0);
		if (ret < 0) {
			eputs("loader: init_module failed: ");
			eputdec(-ret);
			eputc('\n');
			if (-ret == 1)
				eputs("loader: EPERM - need root + SELinux permissive"
				      " (or a module-loading domain)\n");
			if (-ret == 8)
				eputs("loader: ENOEXEC - vermagic/module_layout"
				      " mismatch; rebuild the .ko against this"
				      " kernel\n");
			sys_exit(1);
		}
	}

	eputs("loader: module loaded\n");
	sys_exit(0);
}

/*
 * The C entry point must capture the original stack pointer before the
 * compiler emits its prologue, otherwise sp[0] is a saved register instead
 * of argc.  A naked stub is the portable way to do that.
 */
__attribute__((naked, noreturn)) void _start(void)
{
	asm volatile(
		"mov x0, sp\n"
		"bl  loader_main\n"
		"brk #0\n");
}
