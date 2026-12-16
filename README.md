<p align="center"><img src="docs/logo/cleantv-512.png" width="128" alt="cleanTV logo"></p>

<h1 align="center">cleanTV</h1>

<p align="center"><b>A rooted LG TV that stays rooted, quiet and clean.</b></p>

<p align="center">
  <a href="LICENSE"><img alt="MIT licence" src="https://img.shields.io/github/license/leonardpitzu/cleantv?color=1fb653"></a>
  <a href="https://github.com/leonardpitzu/cleantv/actions/workflows/checks.yml"><img alt="Checks" src="https://github.com/leonardpitzu/cleantv/actions/workflows/checks.yml/badge.svg"></a>
  <a href="https://leonardpitzu.github.io/cleantv/"><img alt="Documentation" src="https://img.shields.io/badge/docs-leonardpitzu.github.io%2Fcleantv-1fb653"></a>
  <img alt="LG webOS 4 and later" src="https://img.shields.io/badge/LG%20webOS-4%20and%20later-a50034">
</p>

**cleanTV** is a small server for rooted LG webOS TVs. It runs on the TV as
one C++ daemon, started at boot, and is controlled from the cleanTV app on the
TV's home screen. It listens on 127.0.0.1 only, so nothing on the network can
reach it. LG's own Home screen stays as it is.

cleanTV is built on [Native Tv](https://github.com/ihtisham1211/native-tv) by
Ihtisham Arif; see [Credits](#credits).

## Features

* **[Blocks LG's firmware updates](https://leonardpitzu.github.io/cleantv/administration/tv-changes/#firmware-updates)**,
  so a root that works stays: the update check is switched off, found updates
  are deleted, LG's update servers are blocked by name and by address, and
  downloads are cancelled.
* **[Blocks ads and tracking](https://leonardpitzu.github.io/cleantv/apps/tv-app/)**
  with a hosts table, at two levels, with an own list on top, and switches
  LG's privacy settings off, ACR (Live Plus) included
  ([what LG's ACR does](https://leonardpitzu.github.io/cleantv/administration/acr/)).
* **[Switches off LG background services](https://leonardpitzu.github.io/cleantv/apps/tv-app/)**
  that the TV does not need.
* **[Keeps a Bluetooth speaker or headphones connected](https://leonardpitzu.github.io/cleantv/apps/tv-app/#bluetooth)**:
  LG connects a paired speaker once at switch-on and plays through the TV's
  speakers when it is still waking; cleanTV connects the chosen one again and
  puts the sound on it.
* **[Bridges the TV to Home Assistant](https://leonardpitzu.github.io/cleantv/integrations/home-assistant/)**
  over MQTT, with discovery, controls, the panel's and the system's health at
  a glance and
  [remote button events](https://leonardpitzu.github.io/cleantv/integrations/home-assistant-remote-buttons/).

## Compatibility

| | |
| :-- | :-- |
| **webOS** | 4 and later |
| **Panels** | OLED and LCD |
| **Access** | Rooted, with the Homebrew Channel; SSH or telnet |
| **Tested** | No TV report of cleanTV yet; the TVs the upstream server ran on are in [Tested TVs](https://leonardpitzu.github.io/cleantv/getting-started/tested-tvs/) |

## Install

FW Block, or another tool that changes the update settings, should be
switched off first, so that it puts back what it changed.

**From the Homebrew Channel.** In the Channel's **Settings**, choose **Add
repository** and enter `https://leonardpitzu.github.io/cleantv/api/apps.json`,
then install **cleanTV** from its list and open it on the TV. The Channel then
offers each new release as an update.

**From the package.** Download `io.github.leonardpitzu.cleantv_<version>_all.ipk`
from the [latest release](https://github.com/leonardpitzu/cleantv/releases/latest),
install it with [webOS Dev Manager](https://github.com/webosbrew/dev-manager-desktop)
or `ares-install`, and open **cleanTV** on the TV. On webOS 11 the first setup
runs once over SSH; the app shows the command.

**From source.** The ARM build needs the
[webOSbrew native SDK](https://github.com/webosbrew/native-toolchain)
(macOS or arm64 Linux):

```bash
git clone --recurse-submodules https://github.com/leonardpitzu/cleantv.git && cd cleantv
python3 cleantv/build.py --sdk ~/webos-sdk/arm-webos-linux-gnueabi_sdk-buildroot
cleantv/lifecycle/deploy.sh <tv-ip>
```

The [installation guide](https://leonardpitzu.github.io/cleantv/getting-started/install/)
has the SDK download, the configuration and the logs;
[Updating and uninstalling](https://leonardpitzu.github.io/cleantv/getting-started/managing/)
has the rest.

## FAQ

**Does cleanTV root the TV?**
No. The TV has to be rooted first, with the
[Homebrew Channel](https://github.com/webosbrew/webos-homebrew-channel).

**How are LG's firmware updates blocked on a rooted TV?**
In layers, after FW Block: LG's update settings, the downloaded update
records, LG's update servers by name and by address, and a guard that cancels
a download.
[What cleanTV changes on the TV](https://leonardpitzu.github.io/cleantv/administration/tv-changes/)
lists each and how it is undone.

**How is ACR (Live Plus) turned off?**
The TV app's Privacy tab switches LG's content recognition setting off, with
LG's ads and promotions and the data the TV sends to LG, and resets the
advertising ID. [What LG's ACR does](https://leonardpitzu.github.io/cleantv/administration/acr/)
sets out what it samples.

**Why does the TV play through its own speakers when a Bluetooth speaker is paired?**
LG tries to connect it once as the TV switches on, and gives up when the
speaker is still waking from standby. The TV app's
[Bluetooth tab](https://leonardpitzu.github.io/cleantv/apps/tv-app/#bluetooth)
(or the Bluetooth Reconnect select in Home Assistant) has cleanTV connect it
again and put the sound on it.

**Does it need a cloud account or internet access?**
No. It runs on the TV, collects no data and shows no ads.

**How is cleanTV updated?**
From its own Homebrew Channel repository, which offers each release as an
update. The new server is set up when the app is next opened or at the next TV
start; see [Updating](https://leonardpitzu.github.io/cleantv/getting-started/managing/#updating).

## Documentation

The site at [leonardpitzu.github.io/cleantv](https://leonardpitzu.github.io/cleantv/)
is built from [docs/](docs/). Vulnerabilities are reported as set out in
[SECURITY.md](SECURITY.md); [Contributing](https://leonardpitzu.github.io/cleantv/development/contributing/)
explains how to build, test and open a pull request.

## Disclaimer

cleanTV runs as root on the TV. It leaves the read-only system partition
alone, but the authors accept no responsibility for damage, a TV that does not
start, a voided warranty or lost data. It is an independent project, not
affiliated with or endorsed by LG Electronics; webOS is a trademark of LG
Electronics.

## Credits

* **[Native Tv](https://github.com/ihtisham1211/native-tv)** by Ihtisham Arif
  and its contributors is where cleanTV comes from. The daemon, the hosts
  blocker, LG's privacy and background-service controls, the Home Assistant
  bridge and the tests are Native Tv's work, cut down here to those parts and
  without Native Tv's own home screen. The git history keeps its commits and
  authors.
* **[FW Block](https://github.com/ohmybahgosh/WEBOS-FW-BLOCK)** by
  OhMyBahGosh is the source of the layers that block LG's firmware updates.
* **[Glasshouse](https://github.com/rorygallagher2024/glasshouse)** by Rory
  Gallagher is the project Native Tv grew out of.

## Licence

MIT, see [LICENSE](LICENSE). Native Tv, FW Block and Glasshouse are MIT too;
their copyright notices are kept in [LICENSE](LICENSE) and [NOTICE](NOTICE).
Bundled third-party work and its licences are in
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
