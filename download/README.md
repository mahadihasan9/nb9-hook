# Download — prebuilt NB9/RT + QX drivers

Everything here is a copy of the corresponding file in `../dist/`, published so
the drivers can be downloaded **without creating a GitHub release**. Use the
**Download raw file** button on any file, or a raw URL:

```
https://github.com/mahadihasan9/nb9-hook/raw/main/download/<file>
```

| File | What it is |
|---|---|
| `install-rt.sh` | **start here** — RT/NB9 (ioctl `601..630`) installer, self-extracting |
| `install-qx.sh` | **start here** — QX (char device, `0x800..0x812`) installer + helper |
| `nb9-rt-module.zip` | APatch / KernelSU / Magisk module for RT (auto-load, bootloop-guarded) |
| `nb9-qx-module.zip` | same for QX |
| `uninstall-nb9qx.sh` | unloads either/both families safely (written by both installers) |
| `nb9.ko` | RT/NB9 kernel module (manual use) |
| `qx.ko` | QX kernel module (manual use) |
| `loader` | static aarch64 loader used instead of `insmod` (bundled in the installers) |
| `qxd` | QX helper that owns the device on fd 3 (bundled in the installers) |
| `symbols-apatch.map`, `symbols-droidspaces.map` | build-id-guarded fallback symbol maps |
| `SHA256SUMS.txt` | checksums of the files above |

These drivers target **Linux 4.19.325-cip136-st20** on Xiaomi `earth`
(Redmi 12C / POCO C55, MT6768). They need **APatch / KernelPatch root**;
KernelSU, SukiSU and Magisk are not used (the module zips are still accepted by
their installers, but root comes from APatch).

## Install (phone)

```sh
# host: copy the installer to the phone
adb push download/install-rt.sh /data/local/tmp/

# phone (root): extracts to /data/local/tmp/nb9 and loads the driver
adb shell su -c 'sh /data/local/tmp/install-rt.sh'

# verify
adb shell su -c '/data/local/tmp/nb9/loader --probe-rt; echo $?'   # 0 = active

# unload both families again
adb shell su -c 'sh /data/local/tmp/uninstall-nb9qx.sh'
```

For QX, run `install-qx.sh` instead — it also starts the tiny
`/data/<six letters>` helper that the QX client discovers through
`/proc/<pid>/exe` + `fd/3`.

The module zips do the same automatically on every boot:

```sh
adb push download/nb9-rt-module.zip /data/local/tmp/
adb shell su -c '/data/adb/apd module install /data/local/tmp/nb9-rt-module.zip'
# reboot; the module loads the driver once sys.boot_completed=1
```

Their bootloop guard retries one interrupted boot and only disables itself
after two consecutive failed boots.

## Verify the download

```sh
sha256sum -c SHA256SUMS.txt
```

## If `init_module` is blocked

Some ROMs deny `init_module` even to root. In that case use the **built-in**
kernel images `04` / `05` from the sibling
[earth-kernel-fix-apatch](https://github.com/mahadihasan9/earth-kernel-fix-apatch)
repository (`output/apatch/04-apatch-nb9-boot.img`,
`output/droidspaces/05-droidspaces-nb9-boot.img`). Patch the image with APatch
first, flash it, and run `install-rt.sh` / `install-qx.sh` once only to start
and stop the userspace helper.

## License

MIT (see `../LICENSE`). The kernel modules declare `Dual MIT/GPL` so they can
use GPL-only kernel symbols.
