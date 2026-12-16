---
description: "cleanTV: a small server for rooted LG webOS TVs that blocks LG's firmware updates, blocks ads and tracking, switches off unneeded background services and bridges the TV to Home Assistant over MQTT."
---

<p align="center"><img src="logo/cleantv-512.png" width="112" alt="cleanTV logo"></p>

# cleanTV

cleanTV is a small server for rooted LG webOS TVs. It runs on the TV as one
C++ daemon, started at boot, and is controlled from the cleanTV app on the
TV's home screen. It does five things:

* **Blocks LG's firmware updates**, so a root that works stays: the update
  check is switched off, found updates are deleted, LG's update servers are
  blocked by name and by address, and downloads are cancelled
  ([what it changes](administration/tv-changes.md#firmware-updates)).
* **Blocks ads and tracking** with a hosts table, at two levels, with an own
  list on top, and switches LG's privacy settings off.
* **Switches off LG background services** that the TV does not need.
* **Keeps a Bluetooth speaker or headphones connected**: LG connects a
  paired speaker once at switch-on and plays through the TV's speakers when it
  is still waking; cleanTV connects the chosen one again
  ([Bluetooth](apps/tv-app.md#bluetooth)).
* **Bridges the TV to Home Assistant** over MQTT, with discovery, controls and
  the panel's and the system's health at a glance
  ([Home Assistant](integrations/home-assistant.md)).

The server listens on 127.0.0.1 only: nothing on the network can reach it, so
it has no password. LG's own Home screen stays as it is.

[Install](getting-started/install.md){ .md-button .md-button--primary } [The TV app](apps/tv-app.md){ .md-button }

## Credits

cleanTV is built on [Native Tv](https://github.com/ihtisham1211/native-tv)
(MIT) by Ihtisham Arif and its contributors, cut down to the parts above, with
the update blocking of [FW Block](https://github.com/ohmybahgosh/WEBOS-FW-BLOCK)
(MIT) by OhMyBahGosh built in. Native Tv grew out of Rory Gallagher's
[Glasshouse](https://github.com/rorygallagher2024/glasshouse) (MIT).
