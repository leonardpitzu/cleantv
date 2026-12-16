#!/bin/sh
# webosbrew boot hook: start the cleanTV daemon.
# Install to /var/lib/webosbrew/init.d/50-cleantv (chmod +x).
# Note: BusyBox run-parts ignores filenames containing a dot (.),
# so this hook must not have a .sh extension in init.d.
# Remove /var/lib/webosbrew/init.d/50-cleantv to uninstall.
# Nothing on the read-only rootfs is touched.
#
# Deliberately defensive: never block boot, never respawn-loop. If the
# daemon is missing, this exits quietly.
#
# Before the daemon starts (about 30 s into boot, see below) the only firmware
# update layers in force are the hosts table and the phone interface copy
# bound here.

DAEMON_BIN=/var/lib/cleantv/native/cleantv-daemon
[ -x "$DAEMON_BIN" ] || exit 0

export PATH="/bin:/sbin:/usr/bin:/usr/sbin:$PATH"

# Nothing records a boot hook's output, so keep a short log of our own, in RAM
# like the server's: it covers this boot only. The ad-block table is bound from
# the same folder over /etc/hosts, and the server refuses one others can write to.
(umask 022; mkdir -p /tmp/cleantv)
BOOTLOG=/tmp/cleantv/boot.log
exec >>"$BOOTLOG" 2>&1
# Each line carries the time since power-on, as the server's own log does, so
# the log shows where a slow start spent it. The wall clock can still be wrong
# this early in boot.
bootlog() { echo "$(date): [up $(cut -d' ' -f1 /proc/uptime)s] $*"; }
# The Homebrew Channel's startup runs init.d once a boot; the lock keeps a
# second run (by hand, say) from starting a second server. /tmp is empty at
# every boot.
if ! mkdir /tmp/cleantv-hook-started 2>/dev/null; then
  bootlog "already run this boot"
  exit 0
fi
bootlog "starting"

# The hosts table (the blocker's lists and the firmware update hosts) bound
# over /etc/hosts before the network is up. The daemon restarts it the same
# way, so this only covers the time before it starts.
if [ -x "$DAEMON_BIN" ] &&
   LD_LIBRARY_PATH="/var/lib/cleantv/native${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
     "$DAEMON_BIN" --restore-adblock; then
  bootlog "native ad-block hosts table restored"
fi

# The firmware update block's copy of the phone gateway's update interface,
# without the calls that start an update. The gateway reads the file once, at
# its start, so the copy is bound here, before it starts; the daemon binds it
# when the block goes on, which counts from the next start. The mark tells the
# daemon this boot's gateway read the copy.
phone_interface=/usr/palm/services/com.webos.service.secondscreen.gateway/interfaces/com.webos.service.update.interface
if [ -f /var/lib/cleantv/update.interface ] && [ -f "$phone_interface" ] &&
   grep -q UPDATE_FROM_REMOTE_APP "$phone_interface" 2>/dev/null &&
   mount --bind /var/lib/cleantv/update.interface "$phone_interface" 2>/dev/null; then
  touch /tmp/cleantv-phone-boot
  bootlog "phone apps kept from starting a firmware update"
fi

# Detach fully so upstart/webosbrew startup is never held up by this.
# cleantvctl starts the watchdog alongside the daemon.
(
  # The Homebrew Channel updates the app's files without running its setup,
  # which the app's page runs only when the app is opened. This hook is a link
  # into the app, so a newer app's setup also runs here, at the next start.
  # Setup keeps the old server when the new one does not come up, and never
  # downgrades.
  version_in() { [ -f "$1" ] && tr -d '[:space:]' < "$1"; }
  app_payload=$(dirname "$(dirname "$(readlink -f "$0")")")
  app_version=$(version_in "$app_payload/cleantv/VERSION")
  if [ -f "$app_payload/install.sh" ] && [ -n "$app_version" ] &&
     [ "$app_version" != "$(version_in /var/lib/cleantv/VERSION)" ]; then
    bootlog "setting up version $app_version from the app"
    bootlog "$(sh "$app_payload/install.sh" </dev/null 2>&1 | tail -n 1)"
  fi
  bootlog "starting the server"
  /var/lib/cleantv/cleantvctl start
) &

exit 0
