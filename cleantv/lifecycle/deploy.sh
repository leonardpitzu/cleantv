#!/usr/bin/env bash
#
# Install cleanTV on the TV, or update it, and start it.
#
# The files go over as one bundle and are unpacked on the TV by the same few
# lines whichever way they get there:
#
#   SSH     when key-based login works - the recommended setup, see "Moving
#           from telnet to SSH" in docs/administration/security.md.
#   telnet  otherwise, through the Homebrew Channel's root shell. Telnet has no
#           file transfer, so the bundle is sent down the connection as text
#           and decoded on the TV.
#
# Deployment needs bash, Python 3, tar, base64 and fold, and the ARM build of the
# server (cleantv/build.py --sdk ...) on the host; ssh and nc are used when
# present (without ssh it uses telnet, without nc it probes the telnet port with
# bash alone). The TV needs no internet connection.
#
# Usage: ./deploy.sh <tv-ip> [--no-persist] [--telnet] [--no-app] [--native-build=DIR]
#   --no-persist  skip the boot hook, so the server does not come back after
#                 the TV restarts
#   --telnet      use telnet even when SSH works
#   --no-app      leave the home screen alone (by default the cleanTV app is
#                 added, or brought up to date)
#   --native-build=DIR  the ARM build to install (defaults to cleantv/build-webos)

set -e

TV=""
PERSIST=1
# The telnet fallback opens its socket through bash's /dev/tcp, so another
# shell cannot run this script. Checked before the first bash-only line, which
# a POSIX shell would otherwise report as a syntax error.
if [ -z "$BASH_VERSION" ]; then
  echo "deploy.sh needs bash: run it as 'bash deploy.sh <tv-ip>'" >&2
  exit 2
fi

FORCE_TELNET=""
APP=1
NATIVE_BUILD=""
for a in "$@"; do
  case "$a" in
    --persist)    PERSIST=1 ;;          # the default; still accepted
    --no-persist) PERSIST="" ;;
    --telnet)     FORCE_TELNET=1 ;;
    --no-app)     APP="" ;;
    --native-build=*) NATIVE_BUILD="${a#*=}" ;;
    -*)           echo "unknown option: $a" >&2; exit 2 ;;
    *)            TV="$a" ;;
  esac
done
if [ -z "$TV" ]; then
  echo "usage: $0 <tv-ip> [--no-persist] [--telnet] [--no-app] [--native-build=DIR]" >&2
  echo "  <tv-ip> is the TV's address, from Settings > Network on the TV." >&2
  exit 2
fi

DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/.." && pwd)"   # cleantv/
NATIVE_BUILD="${NATIVE_BUILD:-$ROOT/build-webos}"
# SSH uses the computer's own keys and known_hosts file. A key or known_hosts
# file of its own for the TV is set in the environment or in
# ~/.config/cleantv/deploy.env (CLEANTV_DEPLOY_ENV names another file):
#   CLEANTV_SSH_KEY=~/.ssh/lg_tv_root
#   CLEANTV_KNOWN_HOSTS=~/.ssh/lg_tv_known_hosts
DEPLOY_ENV="${CLEANTV_DEPLOY_ENV:-${XDG_CONFIG_HOME:-$HOME/.config}/cleantv/deploy.env}"
# shellcheck disable=SC1090
[ -f "$DEPLOY_ENV" ] && . "$DEPLOY_ENV"
SSH_OPTS=(-o BatchMode=yes -o ConnectTimeout=6 -o StrictHostKeyChecking=accept-new)
[ -n "${CLEANTV_SSH_KEY:-}" ] && SSH_OPTS+=(-i "$CLEANTV_SSH_KEY" -o IdentitiesOnly=yes)
[ -n "${CLEANTV_KNOWN_HOSTS:-}" ] && SSH_OPTS+=(-o "UserKnownHostsFile=$CLEANTV_KNOWN_HOSTS")
STAGE=/var/lib/cleantv/.deploy     # on the TV; beside the install so moves are renames

# Every file the TV needs besides the runtime (native/), the boot hook and the
# app's launcher (app/), which are added below. scripts/build-ipk.py reads this
# list too.
FILES="cleantvctl install-app.sh assets/ui.html assets/ui/app.css assets/ui/app.js"

for t in tar base64 fold; do
  command -v "$t" >/dev/null 2>&1 && continue
  echo "Can't install: this computer has no '$t' command. Every Mac, Linux machine" >&2
  echo "and Git Bash window on Windows has one, so try one of those." >&2
  exit 1
done
if ! command -v python3 >/dev/null 2>&1; then
  echo "Can't install: this computer has no 'python3' command, which builds the install bundle." >&2
  exit 1
fi

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

# ---------------------------------------------------------------- the bundle
mkdir -p "$WORK/b"
for f in $FILES; do
  mkdir -p "$WORK/b/$(dirname "$f")"
  case "$f" in
    assets/ui.html) source="$ROOT/web/ui.html" ;;
    assets/ui/*) source="$ROOT/web/${f#assets/}" ;;
    assets/*) source="$ROOT/$f" ;;
    *) source="$DIR/$f" ;;
  esac
  cp "$source" "$WORK/b/$f"
done
cp "$DIR/50-cleantv.sh" "$WORK/b/50-cleantv.sh"
cp "$ROOT/VERSION" "$WORK/b/VERSION"   # what the Homebrew Channel installer compares with its own
python3 "$ROOT/tools/runtime_payload.py" --build "$NATIVE_BUILD" --out "$WORK/b/native"
# The app's launcher, which install-app.sh puts on the home screen: the
# Homebrew package's page without the server inside it ('@PAYLOAD@' left as
# it is), so it only opens the server's page.
python3 - "$ROOT/../hbc/app" "$WORK/b/app" "$(tr -d '[:space:]' < "$ROOT/VERSION")" <<'PY'
import json, os, shutil, sys
source, target, version = sys.argv[1:]
os.makedirs(target)
info = json.load(open(os.path.join(source, 'appinfo.json')))
info['version'] = version
json.dump(info, open(os.path.join(target, 'appinfo.json'), 'w'), indent=2)
json.dump({'id': info['id'], 'version': '1.0.0', 'app': info['id'], 'vendor': info['vendor'],
           'loc_name': info['title']}, open(os.path.join(target, 'packageinfo.json'), 'w'))
page = open(os.path.join(source, 'index.html'), encoding='utf-8').read()
open(os.path.join(target, 'index.html'), 'w', encoding='utf-8').write(page.replace('@VERSION@', version))
for icon in (info['icon'], info['largeIcon']):
    shutil.copyfile(os.path.join(source, icon), os.path.join(target, icon))
PY
# From a git clone, the commit the server is built from, which it shows after
# its version as 0.80.1+55e51e5. Dirty means uncommitted changes to the files
# that go into the install. With the version it was made for, so
# a release installed over this later shows as itself. The TV has no git, so
# this can only be worked out here.
if commit=$(git -C "$DIR" rev-parse --short HEAD 2>/dev/null); then
  dirty=false
  [ -n "$(git -C "$DIR" status --porcelain -- . 2>/dev/null)" ] && dirty=true
  if [ -n "$NATIVE_BUILD" ] && [ -n "$(git -C "$DIR/.." status --porcelain -- cleantv/src/core cleantv/src/service cleantv/src/daemon cleantv/web cleantv/CMakeLists.txt cleantv/build.py cleantv/tools/runtime_payload.py cleantv/third_party/json-c cleantv/third_party/civetweb hbc/app 2>/dev/null)" ]; then
    dirty=true
  fi
  version=$(tr -d '[:space:]' < "$ROOT/VERSION")
  printf '{"version":"%s","commit":"%s","dirty":%s}\n' "$version" "$commit" "$dirty" > "$WORK/b/build.json"
fi
# A config for this particular TV wins over the general one. Either is only
# used where the TV has none yet: its own holds its device id and topics.
if [ -f "$DIR/config.$TV.json" ]; then
  cp "$DIR/config.$TV.json" "$WORK/b/config.seed.json"
elif [ -f "$DIR/config.json" ]; then
  cp "$DIR/config.json" "$WORK/b/config.seed.json"
fi
# ustar is the plainest format, and both the GNU tar on webOS 4 and the BusyBox
# tar on webOS 9 read it. COPYFILE_DISABLE stops macOS adding its ._ files.
# ustar holds owner and group IDs up to 2097151, and a Mac account from a
# directory server can have a larger group ID (1149420193, seen by upstream
# Glasshouse), which made tar refuse every entry. Every entry is written as
# root, which the TV ignores anyway when it unpacks with -o. GNU tar and the tar
# on macOS 15.4 or later take --owner and --group; the one on macOS 10.15 to 15.3
# (libarchive before 3.7.3) takes --uid and --gid instead, and the one on macOS
# 10.14 or older neither, so there the IDs stay as they are.
make_bundle() { ( cd "$WORK/b" && COPYFILE_DISABLE=1 tar --format=ustar "$@" -cf "$WORK/bundle.tar" . ); }
pack_bundle() {
  make_bundle --owner=0 --group=0 2>/dev/null || make_bundle --uid=0 --gid=0 2>/dev/null || make_bundle
}
pack_bundle

SUM=""
if command -v md5sum >/dev/null 2>&1; then
  SUM=$(md5sum < "$WORK/bundle.tar" | cut -d' ' -f1)
elif command -v md5 >/dev/null 2>&1; then
  SUM=$(md5 -q "$WORK/bundle.tar")
fi

# What runs on the TV once the bundle is there, whichever way it arrived. It
# reports with CLEANTV_ lines, which are how this script learns what happened.
install_script() {
  cat <<EOF
S=$STAGE
D=/var/lib/cleantv
fail() { echo "CLEANTV_FAIL \$1"; cd /; rm -rf "\$S"; exit 1; }
cd "\$S" || fail "the files did not arrive"
if [ -n "$SUM" ] && [ "\$(md5sum < bundle.tar | cut -d' ' -f1)" != "$SUM" ]; then
  fail "the files arrived damaged"
fi
mkdir -p x && tar -xof bundle.tar -C x || fail "the TV could not unpack the files"
cd x
# A bundle with no build.json was made outside a git clone, and the one an
# earlier deploy left would name a commit this is not.
[ -f build.json ] || rm -f "\$D/build.json"
# Renamed into place, never written over: BusyBox's shell reads a script as it
# runs it, so overwriting cleantvctl would corrupt the watchdog running out of it.
for f in \$(find . -type f); do
  case "\$f" in ./config.seed.json|./50-cleantv.sh) continue ;; esac
  mkdir -p "\$D/\$(dirname "\$f")"
  mv -f "\$f" "\$D/\$f"
done
if [ ! -f "\$D/config.json" ] && [ -f config.seed.json ]; then
  mv config.seed.json "\$D/config.json" && echo "config set up from this computer's copy"
fi
chmod 600 "\$D/config.json" 2>/dev/null
chmod +x "\$D/cleantvctl"
# The worker 1.5.0 shipped, which the watchdog's own scan replaced, and what
# it kept in flash that now lives in /tmp/cleantv or nowhere. The ad-block table
# stays bound until the new server binds its own from /tmp/cleantv.
rm -f "\$D/native/cleantv-service" "\$D"/cleantv.log "\$D"/cleantv.log.1 "\$D"/cleantv.restarts \\
  "\$D"/adblock_hosts "\$D"/discovery.json "\$D"/oled.json "\$D"/last_app.json "\$D"/remote-battery.json \\
  "\$D"/*.last-good /var/lib/webosbrew/cleantv-boot.log /var/lib/webosbrew/cleantv-boot.log.old
if [ -f "\$D/native/cleantv-daemon" ]; then
  chmod 755 "\$D/native/cleantv-daemon" || fail "could not make native runtimes executable"
fi
if [ -n "$PERSIST" ]; then
  mkdir -p /var/lib/webosbrew/init.d
  # run-parts skips names with a dot in them, so the copy in progress never runs.
  cp 50-cleantv.sh /var/lib/webosbrew/init.d/.50-cleantv.new &&
    chmod +x /var/lib/webosbrew/init.d/.50-cleantv.new &&
    mv -f /var/lib/webosbrew/init.d/.50-cleantv.new /var/lib/webosbrew/init.d/50-cleantv &&
    echo "boot hook installed"
fi
echo "CLEANTV_INSTALLED \$(wc -c < "\$D/cleantvctl")"
cd / && rm -rf "\$S"
"\$D/cleantvctl" restart
sleep 4
"\$D/cleantvctl" status
tail -6 /tmp/cleantv/cleantv.log
# The server answers on 127.0.0.1 only, so it is checked on the TV: it writes
# its heartbeat once it is up. A start takes a few seconds; it has a minute.
n=0
while [ "\$n" -lt 30 ] && [ ! -s /var/run/cleantv.beat ]; do sleep 2; n=\$((n + 1)); done
[ -s /var/run/cleantv.beat ] && echo "CLEANTV_UP"
[ -n "$APP" ] && { sh "\$D/install-app.sh" install 2>&1 || true; }
EOF
}

# ---------------------------------------------------------------- SSH
use_ssh() {
  [ -n "$FORCE_TELNET" ] && return 1
  command -v ssh >/dev/null 2>&1 || return 1
  ssh "${SSH_OPTS[@]}" "root@$TV" true >/dev/null 2>&1
}

deploy_ssh() {
  echo "installing on $TV over SSH ..."
  # shellcheck disable=SC2029  # $STAGE is a fixed path, meant to be filled in here
  ssh "${SSH_OPTS[@]}" "root@$TV" "mkdir -p $STAGE && cat > $STAGE/bundle.tar" < "$WORK/bundle.tar"
  install_script | ssh "${SSH_OPTS[@]}" "root@$TV" 'sh -s' > "$WORK/out" 2>&1 || true
}

# ---------------------------------------------------------------- telnet
# Does anything answer on this port within six seconds? A connection to an
# address nothing is using would otherwise hang for over a minute. nc is asked
# first where the host has it: on macOS, bash's own /dev/tcp open fails now and
# then with "No route to host" on an address nc connects to.
answers() {
  if command -v nc >/dev/null 2>&1 && nc -z -w 6 "$TV" "$1" >/dev/null 2>&1; then
    return 0
  fi
  ( exec 3<>"/dev/tcp/$TV/$1" ) 2>/dev/null &
  p=$!
  for _ in 1 2 3 4 5 6; do
    sleep 1
    if ! kill -0 "$p" 2>/dev/null; then
      wait "$p"
      return $?
    fi
  done
  kill "$p" 2>/dev/null
  return 1
}

deploy_telnet() {
  if ! answers 23; then
    cat >&2 <<EOF

Couldn't reach the TV. Check that it is on and that $TV is its address
(Settings > Network on the TV). If it is, telnet may be switched off in the
Homebrew Channel's settings: switch it on, or set up SSH - see "Moving from
telnet to SSH" in docs/administration/security.md.
EOF
    exit 1
  fi
  if [ -z "$FORCE_TELNET" ]; then
    echo "SSH isn't set up on this TV, so installing over telnet instead."
    echo "(SSH is safer - see \"Moving from telnet to SSH\" in docs/administration/security.md.)"
  fi
  echo "installing on $TV over telnet ..."

  # bash can open a network connection itself, so no telnet program is needed.
  # The open fails now and then on macOS ("No route to host") where the next
  # try connects, so it gets three.
  for attempt in 1 2 3; do
    { exec 3<>"/dev/tcp/$TV/23"; } 2>/dev/null && break
    if [ "$attempt" = 3 ]; then
      echo "Couldn't open a telnet connection to $TV." >&2
      exit 1
    fi
    sleep 1
  done
  cat <&3 > "$WORK/raw" &      # read while writing, so neither side can stall
  reader=$!
  sleep 1
  {
    # No prompts and no echo: otherwise every line sent comes straight back, and
    # the shell prints a continuation prompt for each line of the bundle.
    printf 'PS1=; PS2=; stty -echo; echo __CLEANTV_START__\n'
    sleep 1
    printf "mkdir -p %s && base64 -d > %s/bundle.tar <<'__CLEANTV_B64__'\n" "$STAGE" "$STAGE"
    base64 < "$WORK/bundle.tar" | fold -w 76
    printf '__CLEANTV_B64__\n'
    printf "cat > %s/install.sh <<'__CLEANTV_SH__'\n" "$STAGE"
    install_script
    printf '__CLEANTV_SH__\n'
    printf 'sh %s/install.sh; echo __CLEANTV_DONE__; exit\n' "$STAGE"
  } >&3

  for _ in $(seq 1 150); do
    grep -q '__CLEANTV_DONE__' "$WORK/raw" 2>/dev/null && break
    sleep 1
  done
  exec 3>&-
  kill "$reader" 2>/dev/null || true
  wait "$reader" 2>/dev/null || true
  # Only what the TV printed once the install began: before that come telnet's
  # control bytes, the login banner and the first command echoed back.
  LC_ALL=C tr -cd '\11\12\40-\176' < "$WORK/raw" |
    sed -n '/__CLEANTV_START__/,$p' | grep -Ev '__CLEANTV_(START|DONE)__' > "$WORK/out" || true
}

# ---------------------------------------------------------------- go
if use_ssh; then
  deploy_ssh
else
  deploy_telnet
fi

grep -v '^CLEANTV_' "$WORK/out" | grep -v '^$' || true

fail=$(sed -n 's/^CLEANTV_FAIL //p' "$WORK/out" | head -1)
if [ -n "$fail" ] || ! grep -Eq '^CLEANTV_INSTALLED [1-9][0-9]*' "$WORK/out"; then
  cat >&2 <<EOF

Nothing was installed: ${fail:-the TV did not confirm it received the files}.
Run this again; if it keeps happening, check the TV is still on and connected.
EOF
  exit 1
fi

echo
if ! grep -q '^CLEANTV_UP' "$WORK/out"; then
  cat >&2 <<EOF

The files were installed, but the server did not start within a minute.
Its log is /tmp/cleantv/cleantv.log on the TV.
EOF
  exit 1
fi
echo "done - open cleanTV from the TV's apps"
