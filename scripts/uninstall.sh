#!/system/bin/sh
# SPDX-License-Identifier: MIT
# Safe unload for both driver families (RT/NB9 and QX).
# Usage: sh uninstall-nb9qx.sh [rt|qx|all]
set +e

WHICH="${1:-all}"
QXDIR=/data/local/tmp/qx
RTDIR=/data/local/tmp/nb9

say() { echo "[uninstall] $*"; }

kill_qx_helper() {
	if [ -f "$QXDIR/qxd.pid" ]; then
		PID=$(cat "$QXDIR/qxd.pid" 2>/dev/null)
		[ -n "$PID" ] && kill "$PID" 2>/dev/null
		sleep 1
		[ -n "$PID" ] && kill -9 "$PID" 2>/dev/null
	fi
	if [ -f "$QXDIR/daemon_name" ]; then
		NAME=$(cat "$QXDIR/daemon_name" 2>/dev/null)
		[ -n "$NAME" ] && rm -f "/data/$NAME" 2>/dev/null
	fi
}

loaded() { grep -q "^$1 " /proc/modules 2>/dev/null; }

# Built-in drivers cannot be removed at runtime; the boot image has to be
# replaced.  These flags let the final message stay honest.
QX_BUILTIN=0
RT_BUILTIN=0

do_qx() {
	# The char device is held open by the helper, so stop it first or
	# delete_module returns EBUSY.
	kill_qx_helper
	if loaded qx; then
		say "unloading qx"
		"$QXDIR/loader" -u qx || say "qx unload failed (busy?)"
	fi
	rm -f /dev/.qxnode
	if ! loaded qx && \
	   [ -n "$(awk '$2 == "qx" { print $1; exit }' /proc/devices 2>/dev/null)" ]; then
		QX_BUILTIN=1
	fi
}

do_rt() {
	if loaded nb9; then
		say "unloading nb9"
		"$RTDIR/loader" -u nb9 || say "nb9 unload failed"
	fi
	if ! loaded nb9 && [ -x "$RTDIR/loader" ] && \
	   "$RTDIR/loader" --probe-rt >/dev/null 2>&1; then
		RT_BUILTIN=1
	fi
}

case "$WHICH" in
	qx)  do_qx ;;
	rt)  do_rt ;;
	all) do_qx; do_rt ;;
	*)   echo "usage: $0 [rt|qx|all]" >&2; exit 2 ;;
esac

if [ "$QX_BUILTIN" = "1" ] || [ "$RT_BUILTIN" = "1" ]; then
	say "the driver is built into the running kernel and cannot be unloaded"
	say "the helper process was stopped; QX is unavailable until it is started"
	say "to remove it completely, flash the driverless boot image (02/03)"
	# Keep the loader/ko files: the QX helper can be restarted, and the
	# loadable module can still be used on a driverless kernel.
	exit 1
fi

# If the modules really went away, drop the userspace files.  If not,
# keep them so the user can retry or reboot.
if ! loaded qx && ! loaded nb9; then
	rm -rf "$QXDIR" "$RTDIR" /data/local/tmp/.nb9-rt /data/local/tmp/.nb9-qx
	say "modules unloaded, helper files removed"
else
	say "one or more modules are still loaded; files kept"
	say "reboot to guarantee a clean state"
	exit 1
fi
