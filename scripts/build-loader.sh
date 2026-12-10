#!/usr/bin/env bash
# Build the freestanding aarch64 userspace helpers inside the container.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMAGE="${IMAGE:-earth-kernel-abuild:latest}"

docker run --rm -i \
	--user "$(id -u):$(id -g)" \
	-e HOME=/tmp \
	-v "$ROOT:/mod" \
	-w /mod \
	"$IMAGE" bash -c "
		set -e
		CFLAGS='-static -nostdlib -ffreestanding -fno-stack-protector -fno-pie -no-pie -Os -s -Wall -Wextra'
		aarch64-linux-gnu-gcc \$CFLAGS -o /mod/loader/loader /mod/loader/loader.c
		aarch64-linux-gnu-gcc \$CFLAGS -o /mod/loader/qxd    /mod/loader/qxd.c
		chmod 755 /mod/loader/loader /mod/loader/qxd
	"
file "$ROOT/loader/loader" "$ROOT/loader/qxd"
ls -l "$ROOT/loader/loader" "$ROOT/loader/qxd"
