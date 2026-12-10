#!/system/bin/sh
# SPDX-License-Identifier: MIT
# APatch / KernelSU / Magisk service script for the RT (NB9 601..630) driver.
MODDIR=${MODDIR:-${0%/*}}
PAY="$MODDIR/payload"
STATE=/data/local/tmp/.nb9-rt
TRIAL="$STATE/trial"
OK="$STATE/ok"

# Bootloop guard.  The state files live on /data so it still works when the
# module directory itself is mounted read-only.  seed: first boot after a
# successful one sees ok -> reset.  A trial without ok means the previous boot
# died while the driver was loading, so disable the module.
if [ -f "$STATE/disabled" ]; then
	exit 0
fi
if [ -f "$OK" ]; then
	rm -rf "$STATE"
elif [ -f "$TRIAL" ]; then
	# A single interrupted boot (user reboot, unrelated panic) must not
	# disable the module.  Only a second consecutive failed boot means the
	# driver itself is looping.
	if [ -f "$STATE/retry" ]; then
		echo "[nb9-rt] two failed boots; disabling" > /dev/kmsg 2>/dev/null
		touch "$MODDIR/disable" 2>/dev/null || true
		mkdir -p "$STATE"
		touch "$STATE/disabled"
		exit 0
	fi
	echo "[nb9-rt] previous boot did not stabilize; retrying once" > /dev/kmsg 2>/dev/null
	touch "$STATE/retry"
	rm -f "$TRIAL"
fi
mkdir -p "$STATE"
touch "$TRIAL"

# Module installers (APatch in particular) do not preserve the executable bit
# on payload files, and the module directory may be mounted noexec.  Run a
# private copy from /data/local/tmp instead.
LDR="$STATE/loader"
cp "$PAY/loader" "$LDR" 2>/dev/null || LDR="$PAY/loader"
chmod 0755 "$LDR" 2>/dev/null || true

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

"$LDR" -u nb9 >/dev/null 2>&1 || true

if "$LDR" --probe-rt >/dev/null 2>&1; then
	echo 1 > "$MODDIR/status"
	( sleep 60; touch "$OK" ) &
	exit 0
fi

load_rt() {
	"$LDR" $MAPARG "$PAY/nb9.ko" && return 0
	OLD=$(getenforce 2>/dev/null)
	[ "$OLD" = "Enforcing" ] || return 1
	setenforce 0 2>/dev/null || return 1
	"$LDR" $MAPARG "$PAY/nb9.ko" && { setenforce 1 2>/dev/null; return 0; }
	setenforce 1 2>/dev/null
	return 1
}

load_rt || exit 0
echo 0 > "$MODDIR/status"
( sleep 60; touch "$OK" ) &
