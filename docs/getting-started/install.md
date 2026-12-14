---
description: "Install cleanTV on a rooted LG webOS TV, from the Homebrew Channel package or from source over SSH."
---

# Installing

cleanTV needs a rooted LG TV on webOS 4 or later with the
[Homebrew Channel](https://github.com/webosbrew/webos-homebrew-channel) and
root access (SSH or the Homebrew Channel's telnet). It runs as root, so it
cannot work on a TV that is not rooted.

FW Block, or another tool that changes the same settings, should be switched
off first, so that it puts back what it changed: cleanTV saves the update
settings it finds the first time and restores those when its own block is
switched off.

## Install from the Homebrew Channel

cleanTV has a Homebrew Channel repository of its own, which offers each new
release as an update:

1. In the Homebrew Channel, open **Settings**, choose **Add repository** and
   enter:

    ```text
    https://leonardpitzu.github.io/cleantv/api/apps.json
    ```

2. Install **cleanTV** from the Channel's list.
3. Open **cleanTV** on the TV. The first open installs the server under
   `/var/lib/cleantv`, adds its boot hook and starts it, then shows the app.

## Install the package by hand

1. Download `io.github.leonardpitzu.cleantv_<version>_all.ipk` from the
   [latest release](https://github.com/leonardpitzu/cleantv/releases/latest).
2. Install it on the TV with [webOS Dev Manager](https://github.com/webosbrew/dev-manager-desktop),
   or with the webOS CLI:

    ```bash
    ares-install -d <tv> io.github.leonardpitzu.cleantv_<version>_all.ipk
    ```

3. Open **cleanTV** on the TV, which sets up the server as above.

## First setup on webOS 11

On webOS 11, Homebrew Channel 0.7.3 refuses the app its service (`Denied
method call "exec"`). The app then shows the command that runs the install
once over SSH as root:

```bash
sh /media/developer/apps/usr/palm/applications/io.github.leonardpitzu.cleantv/payload/install.sh
```

That run also grants the app the Homebrew Channel's service, so later opens
and package updates set up the server themselves.

## Install from source

The ARM build needs the [webOSbrew native SDK](https://github.com/webosbrew/native-toolchain),
which has builds for `darwin-arm64`, `darwin-x86_64` and `linux-aarch64` only:

```bash
platform=$(uname -s | tr '[:upper:]' '[:lower:]')-$(uname -m)
mkdir -p ~/webos-sdk
curl -fsSL "https://github.com/webosbrew/native-toolchain/releases/download/webos-d7ed7ee.6/arm-webos-linux-gnueabi_sdk-buildroot_$platform.tar.bz2" | tar -xj -C ~/webos-sdk
~/webos-sdk/arm-webos-linux-gnueabi_sdk-buildroot/relocate-sdk.sh
python3 cleantv/build.py --sdk ~/webos-sdk/arm-webos-linux-gnueabi_sdk-buildroot
```

Then, from the repository root:

```bash
cleantv/lifecycle/deploy.sh <tv-ip>
```

`deploy.sh` uses SSH when key-based login to `root@<tv-ip>` works (the
computer's own keys, or `CLEANTV_SSH_KEY` in `~/.config/cleantv/deploy.env`)
and otherwise the Homebrew Channel's telnet. It copies the server to
`/var/lib/cleantv`, installs the boot hook, starts the server and installs the
cleanTV app. Its flags:

* `--no-persist`: no boot hook, so the server stops at the next reboot.
* `--telnet`: telnet even when SSH works.
* `--no-app`: leave the app out.
* `--native-build=DIR`: the ARM build to install, `cleantv/build-webos` by default.

A `cleantv/lifecycle/config.json` on the computer becomes the TV's
`config.json` on a first deploy.

## Configuration

The server reads `/var/lib/cleantv/config.json`. The MQTT settings are set on
the app's MQTT tab; the rest are set in the file, followed by
`/var/lib/cleantv/cleantvctl restart`.

| Key | Default | What it does |
| :-- | :------ | :----------- |
| `port` | `8080` | The server's port. It listens on 127.0.0.1 only, whatever `host` says |
| `allowControl` | `true` | Lets the app and Home Assistant change settings. `false` makes them read only |
| `allowPower` | `true` | Lets Home Assistant switch the TV off and on |
| `mqtt` | off | The broker and Home Assistant discovery ([Home Assistant](../integrations/home-assistant.md)) |
| `device.id`, `device.name` | `lg_tv`, `LG webOS TV` | The MQTT device id and the name Home Assistant shows |
| `panel` | detected | `"oled"` or `"lcd"`, where detection gets the panel wrong |
| `logging.level` | `"info"` | `"quiet"`, `"info"` or `"debug"` |
| `ntp` | off | A time server for the TV's clock ([Network time](../administration/ntp.md)) |
| `syslog` | off | Forwarding the logs to a syslog server ([Log forwarding](../integrations/syslog.md)) |
| `allowNetworkDebugger` | `false` | Leaves Developer Mode's DevTools port 9998 open to the network |

The server's log is `/var/lib/cleantv/cleantv.log`; the boot hook's is
`/var/lib/webosbrew/cleantv-boot.log`.
