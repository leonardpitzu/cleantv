#!/bin/sh
# Put the server this app carries in place, or bring it up to date, and make
# sure it is running. Run as root by the app's own launch page, through the
# Homebrew Channel's exec service, whenever the server does not answer with the
# version the app was built with. Safe to run any number of times.
#
# Does what deploy.sh does on the TV, from files that arrived inside the app
# rather than over SSH. Installs made either way share /var/lib/cleantv, so one
# made with deploy.sh is upgraded in place, config and all.
#
# Prints one JSON line last, which the launch page reads. `update` as the
# argument retries an update that was put back.

HERE=$(cd "$(dirname "$0")" && pwd)
SRC="$HERE/cleantv"
D=/var/lib/cleantv
HOOKDIR=/var/lib/webosbrew/init.d
LS2_DEV=/var/luna-service2-dev
LS_CONTROL=/usr/sbin/ls-control
# What an update replaces, kept for a server that does not start. The names
# after CLEANTV_ are only moved by cleantv/tests/runtime_package.py.
PREV="$D/.previous"
BEAT=${CLEANTV_BEAT:-/var/run/cleantv.beat}
PIDFILE=${CLEANTV_PIDFILE:-/var/run/cleantv.pid}
UP_WAIT=${CLEANTV_UP_WAIT:-60}
SETTLE=${CLEANTV_UPDATE_SETTLE_SECONDS:-12}

# Empty for a missing file. The redirect is opened before the command's own
# 2>/dev/null applies, so the shell would report the missing file itself.
version_of() { [ -f "$1" ] && tr -d '[:space:]' < "$1"; }
# The version the last update, which was put back, was for.
failed_version() { sed -n 's/.*"version":"\([^"]*\)".*/\1/p' "$D/.update-failed" 2>/dev/null; }
# Whether dotted version $1 is newer than $2. BusyBox sort has no -V.
newer() {
  awk -v a="$1" -v b="$2" 'BEGIN {
    n = split(a, x, "."); m = split(b, y, "."); if (m > n) n = m
    for (i = 1; i <= n; i++) { if (x[i] + 0 > y[i] + 0) exit 0; if (x[i] + 0 < y[i] + 0) exit 1 }
    exit 1 }'
}
running() { [ -x "$D/cleantvctl" ] && "$D/cleantvctl" status 2>/dev/null | grep -q '^running'; }
result() {   # action
  printf '{"ok":true,"action":"%s","version":"%s"}\n' "$1" "$(version_of "$D/VERSION")"
}

# Records where the app lives, so the server can tell when it is uninstalled,
# and that this app, not deploy.sh's copy, is the TV's tile.
adopt() {
  dirname "$HERE" > "$D/.from-homebrew-channel"
}
# A link into this app rather than a copy, as the Homebrew Channel asks: once
# the app is removed the link leads nowhere and nothing runs at boot. Replaces
# the copy an earlier build or deploy.sh left there.
link_hook() {
  # The same for the app itself, whose page has the Homebrew Channel run this
  # as root, and whose hook runs at boot.
  chmod -R go-w "$(dirname "$HERE")" 2>/dev/null
  chmod +x "$SRC/50-cleantv.sh" 2>/dev/null
  mkdir -p "$HOOKDIR" && ln -sf "$SRC/50-cleantv.sh" "$HOOKDIR/50-cleantv"
  grant_exec
}
fail() { printf '{"ok":false,"error":"%s"}\n' "$1"; exit 0; }

# Lets this app's page call the Homebrew Channel's service. Homebrew Channel
# 0.7.3 opens it to the `public` group, which webOS 11 no longer gives apps, so
# the page's exec is refused there and only this script, run as root over SSH,
# can set things up. The grant names this app alone and is a manifest of its
# own: installing the app rewrites the app's client-permissions file, and
# ls-hubd skips a manifest it has already loaded, so an edit to that file does
# not take.
grant_exec() {
  dev=$LS2_DEV
  app=$(basename "$(dirname "$HERE")")
  case "$app" in ''|*[!A-Za-z0-9._-]*) return 0 ;; esac
  [ -f "$dev/manifests.d/org.webosbrew.hbchannel.json" ] || return 0
  perm="$dev/client-permissions.d/$app.hbchannel.json"
  manifest="$dev/manifests.d/$app.hbchannel.json"
  want_perm="{\"$app-*\":[\"org.webosbrew.hbchannel.service.group\"]}"
  want_manifest="{\"version\":\"1.0.0\",\"id\":\"$app.hbchannel\",\"clientPermissionFiles\":[\"$perm\"]}"
  [ "$(cat "$perm" 2>/dev/null)" = "$want_perm" ] &&
    [ "$(cat "$manifest" 2>/dev/null)" = "$want_manifest" ] && return 0
  mkdir -p "$dev/client-permissions.d" &&
    echo "$want_perm" > "$perm" &&
    echo "$want_manifest" > "$manifest" &&
    "$LS_CONTROL" scan-volatile-dirs >/dev/null 2>&1
}

# The files this update is about to replace, kept aside, so that a server which
# does not come up can be put back. An update goes ahead only when all of them
# are kept. They are linked rather than copied, which costs no room: the new files
# go in by rename and leave the old ones as they were, which `.previous` then holds
# alone. Where a link cannot be made the file is copied.
keep_previous() {
  rm -rf "$PREV" "$D/.update-failed"
  ( cd "$S" && find . -type f ) | while read -r f; do
    case "$f" in ./50-cleantv.sh) continue ;; esac
    [ -f "$D/$f" ] || continue
    mkdir -p "$PREV/$(dirname "$f")" || exit 1
    ln "$D/$f" "$PREV/$f" 2>/dev/null || cp -p "$D/$f" "$PREV/$f" || exit 1
  done
}
# The server is up once it has written its first heartbeat, which cleantvctl
# removes when it stops one and the server writes as it finishes starting, and
# has gone on running for a while: the same process, with its heartbeat still
# there. A daemon that gets as far as its event loop and then dies, which the
# watchdog would start again under another pid, is not up.
came_up() {
  waited=0
  while [ ! -s "$BEAT" ]; do
    [ "$waited" -lt "$UP_WAIT" ] || return 1
    sleep 1
    waited=$((waited + 1))
  done
  daemon=$(cat "$PIDFILE" 2>/dev/null)
  case "$daemon" in ''|*[!0-9]*) return 1 ;; esac
  settled=0
  while [ "$settled" -lt "$SETTLE" ]; do
    kill -0 "$daemon" 2>/dev/null || return 1
    [ "$(cat "$PIDFILE" 2>/dev/null)" = "$daemon" ] || return 1
    [ -s "$BEAT" ] || return 1
    sleep 1
    settled=$((settled + 1))
  done
  return 0
}
# An update that did not take is undone: the files it replaced go back by rename,
# as the new ones went in, the old server is started, and what happened is left
# for the server to show. A first install has nothing to go back to.
abandon() {
  if [ -n "$have" ] && [ -d "$PREV" ]; then
    ( cd "$PREV" && find . -type f ) | while read -r f; do
      cp -p "$PREV/$f" "$D/$f.new" && mv -f "$D/$f.new" "$D/$f"
    done
    printf '{"version":"%s","error":"%s, so version %s was put back"}\n' "$want" "$1" "$have" > "$D/.update-failed"
    "$D/cleantvctl" restart >/dev/null 2>&1
  fi
  fail "$1"
}

# Same-version app launches also repair a missing or outdated runtime.
# Newer server installs keep their own runtime when an older app is opened.
runtime_has_file() {
  for listed in $files; do
    [ "$listed" = "$1" ] && return 0
  done
  return 1
}
runtime_complete() {
  for f in cleantv-daemon LICENSE-civetweb.txt LICENSE-json-c.txt runtime.json; do
    [ -f "$SRC/native/$f" ] || return 1
  done
  files=$(sed -n 's/^[[:space:]]*"path":[[:space:]]*"\([^"]*\)".*/\1/p' "$SRC/native/runtime.json")
  [ -n "$files" ] || return 1
  for f in $files; do
    case "$f" in *[!A-Za-z0-9._+-]*|'') return 1 ;; esac
    [ -f "$SRC/native/$f" ] || return 1
  done
  for f in cleantv-daemon LICENSE-civetweb.txt LICENSE-json-c.txt; do
    runtime_has_file "$f" || return 1
  done
}
sync_native() {
  runtime_complete || return 1
  mkdir -p "$D/native" || return 1
  for f in $files runtime.json; do
    if ! cmp -s "$SRC/native/$f" "$D/native/$f"; then
      mkdir -p "$D/native/$(dirname "$f")" || return 1
      cp "$SRC/native/$f" "$D/native/$f.new" || return 1
      chmod 644 "$D/native/$f.new" || return 1
      case "$f" in cleantv-daemon) chmod 755 "$D/native/$f.new" || return 1 ;; esac
      mv -f "$D/native/$f.new" "$D/native/$f" || return 1
    fi
  done
  chmod 755 "$D/native/cleantv-daemon" || return 1
}

# One run at a time. The launch page can start this while a run over SSH is
# still waiting for its server or putting the old one back, and two runs would
# clear each other's stage and copy of the old files. The lock is a symlink, whose
# creation is atomic and whose target says who holds it: the pid and the boot it
# belongs to, so a lock left by a power cut, or by a pid something else has since
# been given, is taken over.
LOCK="$D/.install.lock"
boot_id() { cat /proc/sys/kernel/random/boot_id 2>/dev/null; }
holder_alive() {   # the lock's target, pid:boot
  holder_pid=${1%%:*}
  case "$holder_pid" in ''|*[!0-9]*) return 1 ;; esac
  [ "${1#*:}" = "$(boot_id)" ] && kill -0 "$holder_pid" 2>/dev/null
}
release_lock() { [ "$(readlink "$LOCK" 2>/dev/null)" = "$ME" ] && rm -f "$LOCK"; }
acquire_lock() {
  mkdir -p "$D" || fail "could not create $D"
  if ! ln -s "$ME" "$LOCK" 2>/dev/null; then
    held=$(readlink "$LOCK" 2>/dev/null)
    holder_alive "$held" && return 1
    # Only the lock that was seen to be stale is removed, not one taken meanwhile.
    [ "$(readlink "$LOCK" 2>/dev/null)" = "$held" ] && rm -f "$LOCK"
    ln -s "$ME" "$LOCK" 2>/dev/null || return 1
  fi
  [ "$(readlink "$LOCK" 2>/dev/null)" = "$ME" ]
}

[ -f "$SRC/VERSION" ] || fail "the app has no server files in it"
runtime_complete || fail "the app has an incomplete native runtime"
# Released on every way out, including a signal, which only a trap sees to. The traps
# come first: a signal between taking the lock and setting them would leave it behind.
# Until the lock is this run's they remove nothing.
ME="$$:$(boot_id)"
trap release_lock EXIT
trap 'exit 1' HUP INT TERM
acquire_lock || fail "an install is already running"
want=$(version_of "$SRC/VERSION")
have=$(version_of "$D/VERSION")

# Already this version, or newer - never downgrade: only make sure it is up. At
# a cold boot the launch page can get here before the boot hook has started it.
if [ -n "$have" ] && { [ "$have" = "$want" ] || newer "$have" "$want"; }; then
  if [ "$have" = "$want" ]; then sync_native || fail "could not install the native runtime"; fi
  link_hook
  adopt
  running || "$D/cleantvctl" start >/dev/null 2>&1
  result started
  exit 0
fi

# An update that was put back is not tried again each time the app is opened, which
# would cost the minute the new server is given every time: opening the app leaves
# the old server running. Run with `update` (over SSH) it tries again, as does a
# package newer than the one that failed.
if [ "$1" != "update" ] && [ -n "$have" ] && [ "$(failed_version)" = "$want" ]; then
  running || "$D/cleantvctl" start >/dev/null 2>&1
  link_hook
  result started
  exit 0
fi

# Copied beside the install and renamed into place, never written over: BusyBox's
# shell reads a script as it runs it, so overwriting cleantvctl would corrupt the
# watchdog running out of it.
mkdir -p "$D" || fail "could not create $D"
S="$D/.hbc-stage"
rm -rf "$S"
cp -r "$SRC" "$S" || fail "could not copy the server files"
if [ -n "$have" ] && ! keep_previous; then
  rm -rf "$S" "$PREV"
  fail "there is not enough room to keep the version being replaced"
fi
( cd "$S" && find . -type f ) | while read -r f; do
  case "$f" in ./50-cleantv.sh) continue ;; esac
  mkdir -p "$D/$(dirname "$f")"
  mv -f "$S/$f" "$D/$f"
done
chmod +x "$D/cleantvctl" 2>/dev/null
if [ -f "$D/native/cleantv-daemon" ]; then
  chmod 755 "$D/native/cleantv-daemon" || abandon "could not make native runtimes executable"
fi
# ares-package stores plain files as 0666. The server runs as root, so nothing
# else on the TV may be able to change its code.
chmod -R go-w "$D" 2>/dev/null

# The server answers on the TV only, whatever the config says. One that
# already has a config, from deploy.sh or before, keeps it as it is.
if [ -z "$have" ] && [ ! -f "$D/config.json" ]; then
  printf '{\n  "host": "127.0.0.1"\n}\n' > "$D/config.json"
fi
chmod 600 "$D/config.json" 2>/dev/null

rm -rf "$S"

[ "$(version_of "$D/VERSION")" = "$want" ] || abandon "the new files did not take"
link_hook
adopt
"$D/cleantvctl" restart >/dev/null 2>&1
# An upgrade is reported once the new server is running: the launch page waits
# on this answer.
if [ -n "$have" ]; then
  came_up || abandon "the new server did not start"
  rm -rf "$PREV"
  # The worker 1.5.0 shipped, which the watchdog's own scan replaced, and what
  # it kept in flash that now lives in /tmp/cleantv or nowhere. The new server has
  # bound its ad-block table from /tmp/cleantv in place of the one in flash.
  rm -f "$D/native/cleantv-service" "$D"/cleantv.log "$D"/cleantv.log.1 "$D"/cleantv.restarts \
    "$D"/adblock_hosts "$D"/discovery.json "$D"/oled.json "$D"/last_app.json "$D"/remote-battery.json \
    "$D"/*.last-good "$HOOKDIR"/../cleantv-boot.log "$HOOKDIR"/../cleantv-boot.log.old
  # The page's parts before 1.8.1, which now come as one built file.
  rm -rf "$D/assets/ui" "$D/assets/ui.html"
  result upgraded
else
  result installed
fi
