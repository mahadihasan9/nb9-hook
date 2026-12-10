# Safety and recovery

The drivers run in the kernel, so a bug is not a crash in one app — it is a
panic or a wedged device. The design therefore optimises for two things:

1. **loading cannot take the device down**, and
2. **there is always a way to unload or recover**, even after a bad state.

This document lists the failure modes and what the code does about them.

## Loading

| Failure | What happens |
|---|---|
| Android has no `insmod` | `loader` is a static freestanding ELF; it calls `init_module` itself |
| SELinux denies `init_module` even for root | installers retry once with `setenforce 0`, then restore enforcing; if that is not allowed either, load fails cleanly and nothing is left behind |
| `kptr_restrict=2` zeroes `/proc/kallsyms` | loader falls back to `symbols-*.map`, but only when `/sys/kernel/notes` matches the build-id of the image the map came from |
| `.ko` vermagic mismatch | `init_module` returns `ENOEXEC`/`EINVAL`; loader reports it and exits non-zero before touching kernel state |
| missing symbol | loader refuses to load (`missing=N`) instead of calling `init_module` with a null address |
| `MODVERSIONS` mismatch (`disagrees about version of symbol module_layout`) | the maps carry `! module_layout_crc <hex>` from the target image; the loader rewrites that `__versions` entry before `init_module`. Without a CRC it renames the symbol instead. A wrong map is refused by the build-id check, not by a panic |
| module already loaded | installers unload the old instance first; `delete_module` uses `O_NONBLOCK` so a busy module returns `EBUSY` instead of blocking |

The loader never writes to the module's text beyond the symbol table entries it
must relocate, and it does not patch kernel text at all.

## The syscall-table hook (RT/NB9)

`nb9_init` replaces exactly one data pointer, `sys_call_table[__NR_ioctl]`.

- The containing page is made writable through its PTE/PMD, and the **exact
  original value** (including the `pmd_sect` case) is stored. On teardown the
  original value is written back, not a guessed `wrprotect`, so
  `.data..ro_after_init` and image `.rodata` sections both end up exactly as
  the kernel link created them.
- `WRITE_ONCE`/`READ_ONCE` are used for the slot.
- The slot holds `nb9_entry`, an assembly trampoline. Commands 601..630 branch
  into the module; **every other ioctl tail-branches** to the saved original
  handler, so a task blocked inside the real handler (binder, input, DRM)
  never holds a return address into module text — a precondition for ever
  being able to free that text again.
- Dispatch happens in process context under `nb9_cmd_mutex`; handlers may sleep.
- If the hook cannot be installed, `nb9_init` fails and rolls back the kprobes
  it had registered, so a failed load leaves no half-initialised state.

### Unload order

```
restore sys_call_table entry
drain nb9_active (a task may have fetched the pointer just before the restore)
synchronize_sched()
clear hardware/software/hook breakpoints
destroy touch + gyro devices
unregister do_exit kprobe (re-linking hidden tasks first)
free module
```

The drain runs against a 30 s **wall-clock** deadline (`msleep(20)`, warning
after 5 s left). It is capped so a process stuck in an uninterruptible sleep
cannot hang `rmmod` forever, but a fixed `msleep(1)` iteration count is not
used any more: on a loaded device that stretched to minutes (a live unload
stayed in `Unloading` until the deadline). This is the one residual race in
the design: a task frozen between loading the function pointer and entering it
for longer than the cap could still call freed code. In practice every handler
is bounded by `copy_from_user`, `access_process_vm` or the perf subsystem, and
the window is two instructions wide — rt tasks and preemption are the only way
to be descheduled there at all.

## Hidden processes

`HIDE_PROCESS` unlinks the task from the pid hash / task list. If the module
were unloaded while a process is still hidden, nothing could ever re-link it.

- `nb9_proc_init` registers a `do_exit` kprobe, which re-links a hidden leader
  when it exits normally.
- `OP_CMD_HIDE_PROCESS` **refuses to run** (returns `-EOPNOTSUPP`) if that
  kprobe could not be installed.
- `nb9_proc_exit` walks the hidden list and re-links every leader **before**
  the kprobe is unregistered.
- `RECOVER_PROCESS` re-links explicitly and is safe to call twice.

## Breakpoints and tracking

- Hardware breakpoints use perf events; software breakpoints use the
  `BRK_BP_TYPE_X`/4-byte contract. Invalid type/len/alignment is rejected
  before anything is registered.
- `nb9_bp_clear` and `nb9_bp_destroy` run under the per-table mutex and are
  idempotent.
- The overflow callback only touches state owned by the breakpoint it was
  registered with; it does not follow user pointers.
- Tracking is integer-only (no floating point in kernel context), so it cannot
  corrupt the FP/SIMD state of the interrupted task.

## QX

- The char device is registered with `register_chrdev`; `fops.owner` keeps the
  module refcount up while a client has it open, so `delete_module` returns
  `EBUSY` instead of freeing code under an open fd.
- `qxd` is the only long-lived opener. The uninstaller kills it first and waits
  one second before calling `delete_module`.
- `qx_ioctl` takes the same `nb9_cmd_mutex` as the RT dispatcher.
- The device node is created as `/dev/.qxnode` (mode 600) and removed by the
  uninstaller; the `/data/<name>` helper copy is unlinked immediately and
  exists only as the running process' `(deleted)` executable.

## Uninstaller behaviour

`/data/local/tmp/uninstall-nb9qx.sh` takes `rt`, `qx` or `all` (default):

1. stop the QX helper (TERM, then KILL after a second) and remove its
   `/data/<name>` path,
2. `delete_module` each loaded module with `O_NONBLOCK`,
3. if a module stays loaded, keep the files and tell the user to reboot,
4. if a **built-in** driver is detected (images `04`/`05`), say so honestly:
   the helper is stopped, but only flashing `02`/`03` (or `01` stock) removes
   the kernel side,
5. only delete `/data/local/tmp/{nb9,qx}` when both modules are really gone.

It is safe to run twice and safe to run when nothing is loaded.

## Module zips

The APatch/KernelSU/Magisk zips use a bootloop guard with state under
`/data/local/tmp` (so it still works when the module directory is read-only):

- `service.sh` writes `.nb9-rt/trial` (or `.nb9-qx/trial`), then waits up to
  120 s for `sys.boot_completed=1`, then loads the driver.
- `ok` is written by a background job after 60 s of uptime with the driver
  loaded.
- On the next boot, a fresh `ok` is consumed and a new trial starts; if `trial`
  exists without `ok`, the boot is retried once (`retry` marker), because a
  manual reboot or an unrelated panic must not lock out a working driver.
  Only a second consecutive failed boot writes `disable` (both in the module
  directory and as a local flag) and loads nothing. The device boots normally
  without the driver.

## When something goes wrong

| Symptom | Recovery |
|---|---|
| `install-*.sh` fails with `EPERM`/`EACCES` | run `su -c 'setenforce 0'` manually, run the installer, then `setenforce 1`; or flash `04`/`05` |
| loader says `missing=N` | the kernel is not the supported build, or the fallback map build-id did not match; do not force it |
| `rmmod`/`delete_module` returns `EBUSY` | stop the client/`qxd`, then rerun the uninstaller |
| device unstable after loading | reboot; the module is not persisted by the installer (only the module zip auto-loads, and its guard disables it) |
| built-in driver unwanted | flash `02`/`03` (or `01` stock) |

## Smoke test on the device

RT/NB9:

```sh
su -c 'sh install-rt.sh'
dmesg | grep nb9                       # "nb9: ready (ABI 601..630, sys_ioctl hooked)"
su -c '/data/local/tmp/nb9/loader --probe-rt; echo $?'   # 0 = active
su -c '/data/local/tmp/nb9/loader -u nb9'
su -c '/data/local/tmp/nb9/loader --probe-rt; echo $?'   # 1 = gone
```

QX:

```sh
su -c 'sh install-qx.sh'
awk '$2 == "qx"' /proc/devices         # major registered by the kernel
ls -l "/proc/$(cat /data/local/tmp/qx/qxd.pid)/exe"      # /data/xxxxxx (deleted)
su -c 'sh /data/local/tmp/uninstall-nb9qx.sh qx'
```

On images `04`/`05` the probes succeed immediately (built-in), and only the
QX helper is started or stopped. If the loader prints
`refusing to load with unresolved symbols`, do not use `-f` on a real device:
the kernel is not the supported build or the fallback map build-id did not
match.

The boot partition is only changed by flashing a boot image or the module's
`uninstall.sh`; the installers themselves only write to `/data/local/tmp` and
`/data/<name>`.
