# ABI reference

Two independent userspace contracts are implemented. Both share the same
engine and wire structures; only the transport and the command numbering
differ.

- **RT / NB9** — `kernel.h`, commands `601..630`, sent as
  `ioctl(0, cmd, arg)`. Implemented by intercepting
  `sys_call_table[__NR_ioctl]`.
- **QX** — `qx-对接.h`, commands `0x800..0x812`, sent as
  `ioctl(fd, cmd, arg)` on a private char device.

`arg` is always a userspace pointer (or ignored), exactly like the reference
drops. Return values are `0` on success and a negative errno on error.

## Command map

| RT | QX | Name | Argument | Notes |
|---:|---:|---|---|---|
| 601 | — | `READ` | `COPY_MEMORY` (32 B) | reads target process memory via `access_process_vm` |
| 602 | — | `WRITE` | `COPY_MEMORY` | writes target process memory |
| 603 | `0x803` | `BASE` / `MODULE_BASE` | `MODULE_BASE` | RT: 32 B, QX: 24 B (`pid`, pad, name, base) |
| 604 | — | `GETPID` | — | returns the calling task's pid as the ioctl result |
| 605 | `0x804` | `HIDE_PROCESS` | — | hides the calling process from `/proc` |
| 606 | — | `UN_HOOK` | — | clears breakpoints, touch and the RT hook |
| 607 | `0x805` | `RECOVER_PROCESS` | — | re-links a hidden process |
| 608 | `0x806` | `GYRO` | `gyro_config_cmd` (20 B) | input-device gyro injection |
| 609 | `0x807` | `HWBP_ADD` | `HW_BP_INFO` (360 B) | hardware breakpoint via perf |
| 610 | `0x808` | `HWBP_GET_HITS` | `HWBP_HIT_ARGS` (32 B) | copies `HWBP_HIT_ITEM` (296 B) records |
| 611 | `0x809` | `HWBP_ENABLE` | `HW_BP_INFO` (360 B) | enables (or creates+enables) a breakpoint |
| 612 | `0x810` | `HWBP_CLEAR` | — | removes all hardware breakpoints |
| 613 | `0x811` | `HWBP_DISABLE` | `HW_BP_INFO` | disables a registered breakpoint |
| 614 | `0x812` | `UPDATE_TRACKING` | `TRACKING_DATA` (32 B) | updates the tracking state |
| 615 | — | `HOOK_ATTACH` | `HOOK_ATTACH` (16 B) | inline hook attach |
| 616 | — | `HOOK_DETACH` | — | inline hook detach |
| 617 | — | `HOOK_SET_ROT` | `HOOK_SET_ROT` (68 B) | inline hook register/rotation config |
| 618 | — | `HOOK_STATUS` | `HOOK_STATUS` (72 B) | status probe; side-effect free |
| 619 | — | `HOOK_READREG` | `HOOK_READ_REG` (24 B) | reads a saved register (includes FP regs) |
| 620 | — | `READ_SAFE` | `COPY_MEMORY` | read variant that tolerates faulting pages |
| 621 | — | `WRITE_SAFE` | `COPY_MEMORY` | write variant that tolerates faulting pages |
| 622 | — | `BRK_ADD` | `BRK_BP_INFO` (360 B) | software breakpoint |
| 623 | — | `BRK_GET_HITS` | `BRK_HIT_ARGS` (32 B) | `BRK_HIT_ITEM` (296 B) records |
| 624 | — | `BRK_ENABLE` | `BRK_BP_INFO` (360 B) | enables (or creates+enables) a software breakpoint |
| 625 | — | `BRK_CLEAR` | — | removes all software breakpoints |
| 626 | — | `BRK_DISABLE` | `BRK_BP_INFO` | disables a software breakpoint |
| 627 | — | `BRK_UPDATE_TRACKING` | `TRACKING_DATA` | software-breakpoint tracking update |
| 628 | — | `TOUCH_INIT` | `touch_init` (8 B) | |
| 629 | — | `TOUCH_EVENT` | `touch_event` (16 B) | |
| 630 | — | `TOUCH_DESTROY` | — | |

QX extras:

| QX | Name | Notes |
|---:|---|---|
| `0x800` | `INIT_KEY` | accepts any NUL-terminated key in a `0x100` buffer; APatch/SELinux is the real gate |
| `0x801` | `READ_MEM` | same handler as RT `601` |
| `0x802` | `WRITE_MEM` | same handler as RT `602` |

QX has no inline-hook, touch or safe-copy commands in the header; that part of
the engine exists only in the QX `.ko` because it is shared code, not because
the QX client can reach it.

## Structures

Compile-time checks live in `src/nb9_abi.h` and fail the build if any of these
change:

| Structure | Size |
|---|---:|
| `COPY_MEMORY` | 32 |
| `MODULE_BASE` (RT) | 32 |
| `struct qx_module_base` | 24 |
| `TRACKING_DATA` | 32 |
| `HW_BP_INFO`, `BRK_BP_INFO` | 360 |
| `HWBP_HIT_ITEM`, `BRK_HIT_ITEM` | 296 |
| `HWBP_HIT_ARGS`, `BRK_HIT_ARGS` | 32 |
| `HOOK_ATTACH` | 16 |
| `HOOK_SET_ROT` | 68 |
| `HOOK_STATUS` | 72 |
| `HOOK_READ_REG` | 24 |
| `gyro_config_cmd` | 20 |
| `touch_init` | 8 |
| `touch_event` | 16 |

`HW_BP_INFO` and `BRK_BP_INFO` share one layout; `is_brk` selects how the
kernel programs the breakpoint.

## QX device discovery

The QX client has no fixed device name. Its constructor runs roughly:

```
ls -l /proc/*/exe | grep -E "/data/[a-z]{6} \(deleted\)"
```

then reads `/proc/<pid>/fd/3` for the major/minor pair, rewrites `/data/<name>`
to `/dev/<name>`, `mknod`s it, opens it and unlinks the node. `qxd` reproduces
the helper side of that contract: its executable is copied to
`/data/<six lowercase letters>`, it opens the real node, `dup3`s it to **fd 3**,
closes stdio, is unlinked and sleeps forever. Keep it alive for as long as the
QX client is in use.

## Inferred semantics

These parts were derived from the headers and the vendor binaries rather than
confirmed against a live client:

- the exact tracking effect of `UPDATE_TRACKING` (614 / `0x812`) and
  `BRK_UPDATE_TRACKING` (627),
- which registers `HOOK_READREG` (619) is expected to expose for the FP unit,
- the gyro uprobe contract behind `GYRO` (608 / `0x806`),
- the `rot[2] = 3` encoding used by the inline-hook drops.

The handlers are implemented to the best reading of the headers and are safe
when the client sends unexpected values, but parity with the vendor driver is
not guaranteed for those specific commands.
