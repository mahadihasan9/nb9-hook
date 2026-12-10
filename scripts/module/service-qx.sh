#!/system/bin/sh
# SPDX-License-Identifier: MIT
# APatch / KernelSU / Magisk service script for the QX (0x800..0x812) driver.
MODDIR=${MODDIR:-${0%/*}}
PAY="$MODDIR/payload"
STATE=/data/local/tmp/.nb9-qx
TRIAL="$STATE/trial"
OK="$STATE/ok"
RUNDIR=/data/local/tmp/qx

if [ -f "$STATE/disabled" ]; then
	exit 0
fi
if [ -f "$OK" ]; then
	rm -rf "$STATE"
elif [ -f "$TRIAL" ]; then
	echo "[nb9-qx] previous boot did not stabilize; disabling" > /dev/kmsg 2>/dev/null
	touch "$MODDIR/disable" 2>/dev/null || true
	mkdir -p "$STATE"
	touch "$STATE/disabled"
	exit 0
fi
mkdir -p "$STATE"
touch "$TRIAL"

i=0
while [ "$i" -lt 120 ]; do
	[ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] && break
	sleep 1
	i=$((i + 1))
done

[ -w /proc/sys/kernel/kptr_restrict ] && \
	echo 0 > /proc/sys/kernel/kptr_restrict 2>/dev/null

MAPARG=
if [ -r /sys/kernel/notes ]; then
	LIVE_ID=$(od -An -tx1 -v /sys/kernel/notes 2>/dev/null | tr -d ' \n')
	case "$LIVE_ID" in
	*@BUILDID_APATCH@*)
		MAPARG="--fallback $PAY/symbols-apatch.map"
		;;
	*@BUILDID_DROIDSPACES@*)
		MAPARG="--fallback $PAY/symbols-droidspaces.map"
		;;
	esac
fi

# RT and QX must not both own the ioctl path.
"$PAY/loader" -u nb9 >/dev/null 2>&1 || true

# Stop an old helper (it keeps the char device open, so rmmod would be EBUSY).
[ -f "$RUNDIR/qxd.pid" ] && {
	kill "$(cat "$RUNDIR/qxd.pid")" 2>/dev/null
	sleep 1
}
[ -f "$RUNDIR/daemon_name" ] && {
	rm -f "/data/$(cat "$RUNDIR/daemon_name")" 2>/dev/null
}
"$PAY/loader" -u qx >/dev/null 2>&1 || true

load_qx() {
	"$PAY/loader" $MAPARG "$PAY/qx.ko" && return 0
	OLD=$(getenforce 2>/dev/null)
	[ "$OLD" = "Enforcing" ] || return 1
	setenforce 0 2>/dev/null || return 1
	"$PAY/loader" $MAPARG "$PAY/qx.ko" && { setenforce 1 2>/dev/null; return 0; }
	setenforce 1 2>/dev/null
	return 1
}

MAJOR=$(awk '$2 == "qx" { print $1; exit }' /proc/devices)
if [ -z "$MAJOR" ]; then
	load_qx || exit 0
	MAJOR=$(awk '$2 == "qx" { print $1; exit }' /proc/devices)
fi
[ -n "$MAJOR" ] || exit 0

NODE=/dev/.qxnode
rm -f "$NODE"
mknod "$NODE" c "$MAJOR" 0 || exit 0
chmod 600 "$NODE"

NAME=$(head -c 4096 /dev/urandom | tr -dc 'a-z' | head -c 6)
[ ${#NAME} -eq 6 ] || NAME=qxdrvz
mkdir -p "$RUNDIR"
cp "$PAY/qxd" "/data/$NAME"
chmod 755 "/data/$NAME"
"/data/$NAME" "$NODE" &
echo "$!" > "$RUNDIR/qxd.pid"
echo "$NAME" > "$RUNDIR/daemon_name"
rm -f "/data/$NAME"

( sleep 60; touch "$OK" ) &
