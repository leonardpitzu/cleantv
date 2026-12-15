#!/bin/sh
# Add the cleanTV app to the TV's home screen after an SSH install (deploy.sh),
# or take it away. Runs on the TV, from the tools already there, and is safe to
# re-run: it reinstalls only when the app's files changed.
#
#   install-app.sh [install|remove] [app-folder]
#
# The app is the launcher page that opens the server's page on 127.0.0.1. The
# Homebrew Channel package installs the same app under the same id with the
# server inside it (payload/); that copy is left alone.
#
# Only the developer install service takes an unsigned app; the retail one
# rejects it. Where it is absent or the install does not complete, this exits
# without failing: the server runs whether or not the TV has a tile for it.

ACTION=${1:-install}
SRC=${2:-/var/lib/cleantv/app}
ID=$(sed -n 's/^ *"id": *"\([^"]*\)".*/\1/p' "$SRC/appinfo.json" 2>/dev/null | head -n 1)
[ -n "$ID" ] || ID=io.github.leonardpitzu.cleantv
VER=1.0.0
# Where the developer install service puts an app. CLEANTV_APPS_ROOT is for the
# tests, which run this script against a stand-in tree.
APPS=${CLEANTV_APPS_ROOT:-/media/developer/apps/usr/palm}
APPDIR=$APPS/applications/$ID
PKGDIR=$APPS/packages/$ID

installed() { [ -d "$APPDIR" ]; }
from_homebrew_channel() { [ -f "$APPDIR/payload/install.sh" ]; }
# Everything beside appinfo.json except the package manifest, which is
# installed with the packages. Names are plain, so they are not quoted.
app_files() { ( cd "$SRC" && find . -type f ! -name packageinfo.json ) | sed 's|^\./||' | sort; }

# The install service removes the app; deleting the files behind the app
# manager's back leaves it confused until a reboot. The directories are
# cleared afterwards in case the service could not finish.
remove_app() {
  log=$(mktemp /tmp/cleantv-rm.XXXXXX) || return 0
  luna-send -i -w 60000 luna://com.webos.appInstallService/dev/remove \
    "{\"id\":\"$ID\",\"subscribe\":true}" > "$log" 2>&1 &
  rpid=$!
  n=0
  while [ "$n" -lt 20 ]; do
    installed || break
    grep -q 'errorText\|failed' "$log" 2>/dev/null && break
    sleep 1; n=$((n + 1))
  done
  kill "$rpid" 2>/dev/null
  rm -rf "$APPDIR" "$PKGDIR" 2>/dev/null
  rm -f "$log"
}

command -v luna-send >/dev/null 2>&1 || { echo "no luna-send; skipping the home-screen app"; exit 0; }

if [ "$ACTION" = remove ]; then
  if from_homebrew_channel; then
    echo "the app is the Homebrew Channel's; remove it there"
  elif installed; then
    remove_app
    if installed; then echo "the TV would not remove the app"; else echo "app removed"; fi
  fi
  exit 0
fi

[ -f "$SRC/appinfo.json" ] || { echo "app files not found in $SRC"; exit 0; }
if from_homebrew_channel; then
  echo "app already installed by the Homebrew Channel"
  exit 0
fi
if installed; then
  stale=""
  [ "$(md5sum < "$SRC/packageinfo.json")" = "$(md5sum < "$PKGDIR/packageinfo.json" 2>/dev/null)" ] || stale=1
  for f in $(app_files); do
    [ -z "$stale" ] || break
    [ "$(md5sum < "$SRC/$f")" = "$(md5sum < "$APPDIR/$f" 2>/dev/null)" ] || stale=1
  done
  [ -n "$stale" ] || { echo "app up to date"; exit 0; }
fi

WORK=$(mktemp -d /tmp/cleantv-app.XXXXXX) || exit 0
trap 'rm -rf "$WORK"' EXIT

# The installer wants the app under usr/palm/applications and a matching package
# manifest under usr/palm/packages; without the package manifest it fails.
APP="$WORK/data/usr/palm/applications/$ID"
PKG="$WORK/data/usr/palm/packages/$ID"
mkdir -p "$APP" "$PKG"
cp "$SRC/packageinfo.json" "$PKG/" || exit 0
for f in $(app_files); do
  mkdir -p "$APP/$(dirname "$f")" && cp "$SRC/$f" "$APP/$f" || exit 0
done

printf '2.0\n' > "$WORK/debian-binary"
cat > "$WORK/control" <<CTRL
Package: $ID
Version: $VER
Architecture: all
Maintainer: cleanTV
Description: cleanTV
CTRL

# tar then gzip separately: the BusyBox tar on webOS 9 is built without gzip, so
# `tar -z` is unavailable there.
( cd "$WORK" && tar -cf control.tar ./control && gzip -nf control.tar )
( cd "$WORK/data" && tar -cf ../data.tar ./usr && gzip -nf ../data.tar )

# Assemble the ar archive by hand: BusyBox `ar` extracts but cannot create, and
# the ipk format is just an ar of three members with 60-byte headers.
IPK="$WORK/${ID}_${VER}_all.ipk"
printf '!<arch>\n' > "$IPK"
ar_add() {
  f="$WORK/$1"; sz=$(wc -c < "$f")
  printf '%-16s%-12d%-6d%-6d%-8s%-10d`\n' "$1" 0 0 0 100644 "$sz" >> "$IPK"
  cat "$f" >> "$IPK"
  [ $((sz % 2)) -eq 1 ] && printf '\n' >> "$IPK"   # members are padded to even
  return 0
}
ar_add debian-binary
ar_add control.tar.gz
ar_add data.tar.gz

LOG="$WORK/install.log"
luna-send -i -w 60000 luna://com.webos.appInstallService/dev/install \
  "{\"id\":\"$ID\",\"ipkUrl\":\"$IPK\",\"subscribe\":true}" > "$LOG" 2>&1 &
lpid=$!
n=0
while [ "$n" -lt 25 ]; do
  grep -q '"state":"installed"' "$LOG" 2>/dev/null && break
  grep -q 'errorText\|install failed' "$LOG" 2>/dev/null && break
  sleep 1; n=$((n + 1))
done
kill "$lpid" 2>/dev/null

if grep -q '"state":"installed"' "$LOG" 2>/dev/null; then
  echo "app added to the home screen"
else
  echo "app not installed: this TV's developer install service did not take it"
fi
