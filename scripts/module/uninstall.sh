#!/system/bin/sh
# SPDX-License-Identifier: MIT
# Runs when the APatch / KernelSU / Magisk module is removed.
MODDIR=${MODDIR:-${0%/*}}
PAY="$MODDIR/payload"

# Stop the QX helper first: it holds the char device open.
if [ -f /data/local/tmp/qx/qxd.pid ]; then
	kill "$(cat /data/local/tmp/qx/qxd.pid)" 2>/dev/null
	sleep 1
fi
if [ -f /data/local/tmp/qx/daemon_name ]; then
	rm -f "/data/$(cat /data/local/tmp/qx/daemon_name)" 2>/dev/null
fi

LDR=/data/local/tmp/.nb9-rt/loader
mkdir -p /data/local/tmp/.nb9-rt
cp "$PAY/loader" "$LDR" 2>/dev/null || LDR="$PAY/loader"
chmod 0755 "$LDR" 2>/dev/null || true
"$LDR" -u qx >/dev/null 2>&1
"$LDR" -u nb9 >/dev/null 2>&1

rm -f /dev/.qxnode

# If a module is still in the kernel keep the userspace copies so the user can
# retry or reboot; the manager removes MODDIR itself either way.
if grep -qE '^(qx|nb9) ' /proc/modules 2>/dev/null; then
	echo "[nb9] a driver is still loaded; reboot before reinstalling" >&2
	exit 0
fi

rm -rf /data/local/tmp/qx /data/local/tmp/nb9 \
       /data/local/tmp/.nb9-rt /data/local/tmp/.nb9-qx
