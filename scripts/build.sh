#!/usr/bin/env bash
# Build the out-of-tree module inside the earth toolchain container.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMAGE="${IMAGE:-earth-kernel-abuild:latest}"
KDIR_HOST="${KDIR_HOST:-$ROOT/../earth-kernel-fix-apatch/android_kernel_xiaomi_earth}"
OUT_HOST="${OUT_HOST:-$ROOT/../earth-kernel-fix-apatch/out}"

[[ -d "$KDIR_HOST" ]] || { echo "missing kernel source: $KDIR_HOST" >&2; exit 1; }
[[ -d "$OUT_HOST" ]]  || { echo "missing kernel build dir: $OUT_HOST" >&2; exit 1; }

JOBS="${JOBS:-$(nproc)}"
KCFLAGS="${KCFLAGS:--Wno-memset-elt-size -Wno-stringop-truncation -Wno-stringop-overflow -Wno-array-bounds -Wno-address-of-packed-member -Wno-format-overflow -Wno-maybe-uninitialized -Wno-unused-but-set-variable -Wno-misleading-indentation -Wno-format-truncation}"

docker run --rm -i \
	--user "$(id -u):$(id -g)" \
	-e HOME=/tmp \
	-v "$ROOT:/mod" \
	-v "$KDIR_HOST:/kernel" \
	-v "$OUT_HOST:/kout" \
	-w /mod \
	"$IMAGE" bash -c "
		set -e
		export ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
		make -C /kernel O=/kout M=/mod \
			ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- \
			KCFLAGS='$KCFLAGS' -j$JOBS \
			modules
	"
