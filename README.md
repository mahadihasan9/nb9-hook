# nb9-hook — clean-room NB9/RT + QX drivers for Xiaomi `earth`

Out-of-tree drivers for **Linux 4.19.325-cip136-st20** on the Xiaomi `earth`
family (Redmi 12C / POCO C55, MT6768, aarch64). They implement the two userspace
ABIs found in the vendor drops, on top of APatch / KernelPatch root only — no
KernelSU, SukiSU or Magisk staging is needed.

| Family | Transport | Command range | Header |
|---|---|---|---|
| **RT / NB9** | `ioctl(0, 601..630, arg)` via a `sys_call_table[__NR_ioctl]` data hook | 601–630 | `kernel.h` |
| **QX** | char device, `ioctl(fd, 0x800..0x812, arg)` | 0x800–0x812 | `qx-对接.h` |

The engine behind both is shared: process memory read/write, PID/base lookup,
process hide/recover, gyro injection, touch injection, hardware breakpoints
(`HW_BP_INFO`, 360 bytes) and software breakpoints (`BRK_BP_INFO`, 360 bytes),
hit collection and tracking. Only the front-end (command numbering and
`MODULE_BASE`, 32 vs 24 bytes) differs.

Everything is **MIT licensed**, but the modules declare
`MODULE_LICENSE("Dual MIT/GPL")` so they may call GPL-only kernel symbols.

## Deliverables (`dist/`)

| File | What it is |
|---|---|
| `install-rt.sh` | self-extracting installer for RT/NB9 (embedded `loader` + `nb9.ko` + symbol maps) |
| `install-qx.sh` | self-extracting installer for QX (embedded `loader` + `qx.ko` + `qxd` + maps) |
| `uninstall-nb9qx.sh` | safe unload for **both** families; written by either installer to `/data/local/tmp/uninstall-nb9qx.sh` |
| `nb9-rt-module.zip` | APatch / KernelSU / Magisk module for RT, with bootloop guard |
| `nb9-qx-module.zip` | same for QX |
| `loader`, `qxd`, `nb9.ko`, `qx.ko` | plain payload files, for manual use |
| `symbols-apatch.map`, `symbols-droidspaces.map`, `symbols.map` | build-id-guarded fallback symbol maps |
| `SHA256SUMS.txt` | checksums for everything above |

## Quick start

Both installers must run as root and extract into their own directory:

```sh
# RT / NB9 (ioctl 601..630)
su -c 'sh install-rt.sh'

# QX (0x800..0x812).  Starts the tiny /data/<6 letters> helper too.
su -c 'sh install-qx.sh'

# Unload whichever is loaded (safe to run twice):
su -c 'sh /data/local/tmp/uninstall-nb9qx.sh'
```

The installers:

1. extract the payload to `/data/local/tmp/{nb9,qx}/`,
2. try `echo 0 > /proc/sys/kernel/kptr_restrict` (best effort),
3. pick the fallback map only if `/sys/kernel/notes` matches one of the two
   known earth build-ids,
4. unload the other family first (RT and QX must not both own the ioctl path),
5. call the loader; if SELinux denies `init_module`, retry briefly in permissive
   and restore enforcing immediately,
6. detect a **built-in** driver (kernel images `04`/`05` from the
   `earth-kernel-fix-apatch` repo) and skip loading,
7. write `/data/local/tmp/uninstall-nb9qx.sh`.

For QX, the helper `qxd` is copied to `/data/<six lowercase letters>`, opened
the device, moves it to **fd 3**, closes stdio and sleeps. The file is then
unlinked, so `/proc/<pid>/exe` shows the `/data/[a-z]{6} (deleted)` path the QX
client scans for; the client reads `/proc/<pid>/fd/3`, mknods `/dev/<name>`,
opens it and unlinks it.

## How loading works without `insmod`

Android often ships no `insmod` and SELinux may deny `init_module` even to
uid 0. `loader` is a **freestanding static aarch64 ELF** (no libc) that:

1. reads `/proc/kallsyms` (or `--symmap FILE`),
2. resolves every non-weak undefined symbol of the `.ko` — including the
   unexported `sys_call_table`, `init_mm` and `tasklist_lock` — and rewrites
   the symbol entries to `SHN_ABS` with the live address,
3. calls `init_module` (arm64 syscall 105) and, with `-u NAME`, `delete_module`
   (106) with `O_NONBLOCK` so a busy module returns `EBUSY` instead of hanging.

This also bypasses `MODVERSIONS` CRC checks for the patched symbols, which is
required because the drivers use symbols that are not in `Module.symvers`.

When `kptr_restrict=2` zeroes `/proc/kallsyms`, pass `--fallback symbols.map`.
The maps are generated from the exact `System.map` of each image and are only
used after the build-id check, because a wrong address would crash the kernel.

`loader -n module.ko` patches and verifies without loading; `loader -p`
(`--probe-rt`) reports whether the RT driver is already active (built in or
previously loaded).

## Safety model

- The RT hook replaces **one data pointer** in `sys_call_table`; it never
  patches kernel text. The PTE/PMD of that slot is made writable for the store
  and the exact original protection is restored, including the original-flags
  save used by the teardown.
- Every command runs under `nb9_cmd_mutex`, in process context, so handlers may
  sleep and cannot race each other.
- `nb9_exit` stops new dispatches (`nb9_active` drain), waits with
  `synchronize_sched()`, restores the table entry and unregisters kprobes.
- Hidden processes are re-linked **before** the `do_exit` kprobe is
  unregistered, so a hide can never outlive the code that knows how to undo it.
- `OP_CMD_HIDE_PROCESS` refuses to run when the `do_exit` guard could not be
  installed.
- Breakpoint tables and PTE state are torn down under their own locks; a failed
  probe registration is reported and does not leave a dangling hook.
- The QX device is `O_NONBLOCK`-friendly; `delete_module` is tried with
  `O_NONBLOCK` and `EBUSY` is reported, never retried forever.
- Module zips carry a bootloop guard: a `.trial` marker under
  `/data/local/tmp/.nb9-rt` / `.nb9-qx` is written before loading and `.ok`
  only after the boot has stayed up for a minute; a second boot that sees
  `.trial` without `.ok` disables the module (even when the module directory
  itself is read-only).

If something still goes wrong, the recovery path is always the same: reboot
(or flash `02`/`03`, or `01` stock), then run the uninstaller. Nothing here
changes the boot partition or the ramdisk.

## Building

Requires the `earth-kernel-abuild:latest` Docker image and the sibling
`earth-kernel-fix-apatch` checkout (kernel tree + `out/` build directory with
`CONFIG_MODVERSIONS=y`, `CONFIG_KALLSYMS_ALL=y`, no KASLR):

```sh
./scripts/build-all.sh        # modules -> loader/qxd -> maps -> installers -> zips -> SHA256SUMS
```

Individual steps:

```sh
./scripts/build.sh            # nb9.ko + qx.ko (Docker, aarch64 GCC)
./scripts/build-loader.sh     # static freestanding loader + qxd
python3 scripts/mkmap.py      # dist/symbols-apatch.map / symbols-droidspaces.map
python3 scripts/package.py    # dist/install-rt.sh / install-qx.sh / uninstall
python3 scripts/mkmodulezip.py# dist/nb9-{rt,qx}-module.zip
python3 scripts/verify_dist.py # payload/map/checksum self-check (no device needed)
```

The fallback maps are regenerated from
`../earth-kernel-fix-apatch/out{,-droidspaces}/System.map`; build-ids come from
the matching `vmlinux` files (`scripts/kernel_meta.py`).

## Built-in fallback images

If `init_module` is blocked on your ROM, the same sources are linked directly
into the kernel by the `earth-kernel-fix-apatch` repository:

- `output/apatch/04-apatch-nb9-boot.img` — APatch kernel + both drivers
- `output/droidspaces/05-droidspaces-nb9-boot.img` — Droidspaces + both drivers

Built-in drivers cannot be unloaded at runtime; flash `02`/`03` to go back.
The QX client still needs `qxd`, so run `install-qx.sh` once — it detects the
built-in device and only manages the helper.

## Compatibility

- Kernel release `4.19.325-cip136-st20` (`SMP preempt mod_unload modversions aarch64`).
- Both earth variants (standard APatch and Droidspaces) share the same symbol
  order, but the two fallback maps are generated and guarded separately.
- Struct layouts are checked at compile time in `src/nb9_abi.h`
  (`COPY_MEMORY` 32, `HW_BP_INFO`/`BRK_BP_INFO` 360, hit items 296,
  `HWBP_HIT_ARGS`/`BRK_HIT_ARGS` 32, `HOOK_STATUS` 72, …).

Some behaviours are inferred from the vendor headers and drops rather than
confirmed on a live client: the exact semantics of `614`/`627` tracking, FP
register modification through `619`, gyro uprobe semantics, and the inline-hook
`rot[2]=3` encoding. See `docs/ABI.md` and `docs/SAFETY.md` before relying on
them for anything destructive.

## License

MIT — see `LICENSE`. Kernel modules are `Dual MIT/GPL` to keep access to
GPL-only symbols; the freestanding loader and helper are MIT.
