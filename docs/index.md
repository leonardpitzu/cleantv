---
description: "Open-source dashboard, privacy controls and Home Assistant MQTT bridge for rooted LG webOS TVs. Turn off ACR and ads, debloat apps, protect OLED panels, remap the remote."
---

<p align="center"><img src="logo/cleantv-512.png" width="112" alt="cleanTV logo: an n whose arch is a screen corner, with a green pixel"></p>

# cleanTV

**Your TV, your rules.** An open-source dashboard, privacy toolkit and Home Assistant bridge for rooted LG webOS TVs.

> [!NOTE]
>
> ## The TV belongs to its owner.
>
> cleanTV is for owners who do not want a network-connected appliance used as
> a platform for advertising, telemetry and vendor-controlled experiences. It
> brings control, visibility and automation back to the device: ways to remove
> ads, withdraw from agreements and services that monetise the owner's data,
> and a simpler TV, with customisation and local smart-home integration.
>
> cleanTV itself is local and transparent, and needs no cloud service. It
> collects no data, shows no ads and has no dark patterns.

cleanTV is a server that runs directly on a rooted LG webOS TV, with a live dashboard for any phone or computer browser and a native app on the TV itself.

cleanTV grew out of [Glasshouse](https://github.com/rorygallagher2024/glasshouse) by Rory Gallagher and is now its own project: the server is a C++ daemon with no Node on the TV, and the TV has a native app in Google TV's design, with Apple TV and OLED Care looks to choose from. It supports webOS 4 and later; Glasshouse covers webOS 2 and 3.

[Install](getting-started/install.md){ .md-button .md-button--primary } [See the dashboard](dashboard/index.md){ .md-button } [Buy me a coffee](support.md){ .md-button }

<p align="center">
  <a href="screenshots/tv-home-google-tv.jpg"><img src="screenshots/tv-home-google-tv.jpg" alt="The cleanTV app's Home in the default Google TV theme: a featured title, the apps and top picks" width="290"></a>
  &nbsp;
  <a href="screenshots/tv-home-oled-care.jpg"><img src="screenshots/tv-home-oled-care.jpg" alt="The cleanTV app's Home in the OLED Care theme: true black, the apps, the HDMI inputs and the panel's hours" width="290"></a>
  &nbsp;
  <a href="screenshots/tv-home-apple-tv.jpg"><img src="screenshots/tv-home-apple-tv.jpg" alt="The cleanTV app's Home in the Apple TV theme: the featured title at the top left and a dark glass dock of landscape app tiles" width="290"></a>
</p>
<p align="center"><sub>The TV app in its three themes: Google TV, the default, OLED Care, for OLED panels, and Apple TV. Rendered by the TV app against a webOS emulator, not photographed on a TV; the HDMI inputs and the panel figures are sample values.</sub></p>

<p align="center">
  <video controls preload="none" poster="media/cleantv-promo-poster.jpg" width="640">
    <source src="media/cleantv-promo.mp4" type="video/mp4">
    <a href="media/cleantv-promo.mp4">Watch the 54-second cleanTV overview video</a>
  </video><br>
  <sub>A 54-second overview, silent with captions. The TV footage is rendered by the TV app with stand-in data, not filmed on a TV.</sub>
</p>

## What it does

* **[Control the TV without the cloud](dashboard/control.md).** D-pad, typing into the TV's text fields, volume, playback keys, app launcher, picture presets, sound output, power and reboot.
* **[See what the TV collects, and switch it off](dashboard/privacy.md).** LG's content recognition (ACR, Live Plus), the advertising identifier, data agreements, and an on-TV blocker for LG's ad and telemetry servers, whose list can be downloaded for a router, Pi-hole or AdGuard Home. [What LG's ACR does](administration/acr.md).
* **[Debloat and clean up](dashboard/apps.md).** Install Homebrew Channel apps, uninstall LG apps, stop background services, hide system apps from the launcher.
* **[Guard risky actions with an admin PIN](administration/security.md).** A four-digit PIN, asked in the TV's first-run setup, is needed to install and remove apps, change SSH keys, restore a backup and use the power actions, on the TV and in the dashboard.
* **[Control power and standby](dashboard/advanced.md#power-and-standby).** Stay on the network while off, Quick Boot, Wake-on-LAN, Always Ready, the On and Off timers, and a switch that [blocks LG's firmware updates](dashboard/advanced.md#system-updates), which can take root access away.
* **[Remap the remote's buttons](dashboard/apps.md#remote-keys).** Point Netflix, Prime Video, Guide and the colour keys at any app, HDMI input or Live TV, or have a button only tell Home Assistant.
* **[Install the dashboard as an app](dashboard/index.md#install-as-an-app).** A web app manifest and icons put it on a phone's home screen or a computer's app list.
* **[Replace the screen saver](dashboard/screen-savers.md)** with a clock, starfield, fireworks or the TV's own readings. On supported TVs it can start after one or two idle minutes.
* **[TV report](dashboard/server.md).** The versions, model and which readings the TV answered, with nothing private in them, to paste into an issue.
* **[Volume ceiling](dashboard/advanced.md#volume-ceiling).** A maximum volume that holds whoever sets it, a lower limit at night and a start-up volume for when the TV comes on.
* **[Switch the TV off when idle](dashboard/advanced.md#switch-off-when-idle).** After 15 minutes to eight hours with no key press, no change and nothing playing, with a toast a minute before; an HDMI input is never switched off.
* **[Protect and monitor an OLED panel](dashboard/oled-care.md).** Panel hours, Pixel Refresher scheduling, and switches for screen shift, logo dimming, ASBL and Global Stress Reduction.
* **[TV themes](apps/tv-app.md#tv-theme).** Google TV, Apple TV (tvOS's Home: a glass dock of landscape app tiles that lift, under the featured title), or OLED Care for OLED panels: true black, dimmed icons, a ring for focus and a layout that moves a few pixels. OLED Care's Home is the apps, the inputs and the panel's hours, with no film picks, and an OLED panel is offered it once.
* **[Check the game's frame rate](dashboard/game.md).** On TVs with LG's Game Optimizer, the frame rate in large type while the source uses VRR, beside the Optimizer's settings.
* **[Monitor the hardware](dashboard/metrics.md).** SoC temperature, per-core CPU load, memory, swap, Wi-Fi signal and throughput.
* **[Update from the dashboard](dashboard/server.md).** The Server tab says when a newer release is out, when asked or once a day if switched on, and on a TV that has the app package installs it after a confirmation, putting the old files back if the new server does not start. The TV contacts GitHub only on request.
* **[Back up the settings](dashboard/server.md)** to a file or once a day on the TV, and restore them on the same TV or another.
* **[Read the TV's logs](dashboard/tools.md)** in one searchable timeline in the browser, with no SSH, and with private details hidden when copied or exported.
* **[Connect it to Home Assistant](integrations/home-assistant.md).** An MQTT bridge with Discovery exposes the TV as one device; the remote's buttons can trigger automations. [Prometheus metrics](integrations/prometheus.md) and [log forwarding](integrations/syslog.md) are there for monitoring.
* **[Open the service menu](dashboard/service-menu.md)** from a browser, with no service remote, and unlock it where newer firmware cuts it down.
* **[Use it in ten languages](dashboard/server.md).** English, Arabic, French, Hungarian, Italian, Polish, Portuguese, Brazilian Portuguese, Russian and Spanish. The dashboard follows the browser's language, with a Language setting on the Server tab, and shows the TV's own messages in it too. The Spanish is [partly machine-translated](development/strings.md#spanish), the other eight [came from Glasshouse](development/strings.md#the-other-languages) and cover about three quarters of the dashboard, and none has been read by a native speaker for cleanTV.
* **[Use it on the TV itself](apps/tv-app.md).** A native app on the home screen, driven by the remote and [drawn at 60 frames a second](apps/tv-app.md#how-smooth-it-is).

## Compatibility

* **webOS**: 4 and later. The native server is verified on one TV, an LG B3 on webOS 10.3.2; reports from 48 TVs on earlier releases are in [Tested TVs](getting-started/tested-tvs.md). LG names its versions two ways: [webOS version numbers](getting-started/tested-tvs.md#webos-version-numbers).
* **Panels**: OLED (panel wear telemetry, burn-in controls and the OLED Care TV theme) and LCD (the OLED Care tab hides itself; the theme can still be chosen).
* **Access**: rooted with the [Homebrew Channel](https://github.com/webosbrew/webos-homebrew-channel), over SSH or telnet. The TV needs no internet access.

cleanTV running on a model that is not listed? A [TV report](https://github.com/ihtisham1211/native-tv/issues/new?template=tv_report.md) with the model and webOS version adds it to the table.

## Disclaimer

**Use this software at your own risk.**

* **Root access and hardware.** This runs custom software with `root` privileges on an embedded TV OS. It is designed to be lightweight and to leave the read-only rootfs untouched, but the author accepts **no responsibility** for damage, bootloops, bricked devices, voided warranties, data loss or panel issues.
* **Power and control commands.** Reboot, power off, screen blanking and Pixel Refresher scheduling issue low-level `luna-send` calls. Understand what each does before using it.
* **Trademarks.** An independent, unofficial community project, not affiliated with or endorsed by LG Electronics. webOS is a trademark of LG Electronics.
* **Third-party components.** Fonts, icons and libraries keep their own licences, listed in [THIRD-PARTY-NOTICES.md](https://github.com/ihtisham1211/native-tv/blob/main/THIRD-PARTY-NOTICES.md).

## License

MIT. See [LICENSE](https://github.com/ihtisham1211/native-tv/blob/main/LICENSE).

## Credits

cleanTV grew out of [Glasshouse](https://github.com/rorygallagher2024/glasshouse) by Rory Gallagher, released under the MIT licence; his copyright notice is kept in [LICENSE](https://github.com/ihtisham1211/native-tv/blob/main/LICENSE). The dashboard's Spanish reuses Glasshouse's translations, which are also MIT, and so do its Arabic, French, Hungarian, Italian, Polish, Portuguese, Brazilian Portuguese and Russian, contributed there by [the translators](development/strings.md#the-other-languages). Bundled third-party work, with its licence ([THIRD-PARTY-NOTICES.md](https://github.com/ihtisham1211/native-tv/blob/main/THIRD-PARTY-NOTICES.md) has the texts):

* [CivetWeb](https://github.com/civetweb/civetweb): the HTTP server (MIT)
* [json-c](https://github.com/json-c/json-c): JSON, from the webOSbrew SDK (MIT)
* [NanoSVG](https://github.com/memononen/nanosvg): SVG rendering on the TV (zlib)
* [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library) by Project Nayuki: the QR codes (MIT)
* [StevenBlack/hosts](https://github.com/StevenBlack/hosts): the advertising hosts reviewed for the blocker (MIT)
* [Life's Good Without Spying](https://github.com/lewisdoesstuff/lifesgoodwithoutspying) by Lewis Wood: LG ad, tracking and platform host names in the blocker's lists, by way of Glasshouse (MIT)
* [Roboto](https://github.com/googlefonts/roboto-3-classic) and [Google Sans Flex](https://github.com/googlefonts/googlesans-flex): fonts (Apache-2.0, OFL-1.1)
* [Material Design Icons](https://pictogrammers.com/library/mdi/) and [Material Symbols](https://fonts.google.com/icons): icons (Apache-2.0)
