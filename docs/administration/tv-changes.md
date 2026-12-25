---
description: "Every change cleanTV makes to a rooted LG webOS TV, and how each one is undone."
---

# What cleanTV changes on the TV

Nothing on the read-only root filesystem is written. What cleanTV changes is
bind mounts over it, firewall rules, LG's own settings, and files under
`/var/lib/cleantv` and `/var/lib/webosbrew`.

## Files and startup

| Change | Where | Undone by |
| :----- | :---- | :-------- |
| The server, its config and the state of what it changed | `/var/lib/cleantv`. A file is written only when a setting or a rule changes | Uninstalling |
| Boot hook that starts the server | `/var/lib/webosbrew/init.d/50-cleantv`, a link into the app when installed from the Homebrew Channel. When the app carries another version than `/var/lib/cleantv/VERSION`, it runs the app's setup before starting the server | Uninstalling |
| Boot hook that holds switched-off services down | `/var/lib/webosbrew/init.d/20-cleantv-services`, only once a service is switched off | Switching the services back on, or uninstalling |
| Logs and readings | `/tmp/cleantv`, in RAM: the server's log, its restarts, the boot hook's log, the ad blocker's hosts table, and the readings it keeps between starts (the last app, the OLED counters, the remote's battery) | A reboot |
| The server's own bus role | At each start, `cleantvctl` writes a role, a client permission and a manifest named `io.github.leonardpitzu.cleantv.daemon` under `/var/luna-service2-dev/`, which let `/var/lib/cleantv/native/cleantv-daemon` call LG's services itself rather than through `luna-send`, and has the bus hub reread them when they change | Uninstalling |
| Homebrew Channel's service granted to the app | On a Homebrew Channel install, `install.sh` writes a client permission for `io.github.leonardpitzu.cleantv` under `/var/luna-service2-dev/` | Uninstalling |
| The cleanTV app | `io.github.leonardpitzu.cleantv`: the Homebrew Channel package, or a developer app that `deploy.sh` installs from `/var/lib/cleantv/app` | Removing the package, or `install-app.sh remove` |
| Overrides for one TV | `/var/lib/cleantv/native.env`, `NAME=value` lines that `cleantvctl` loads before it starts the daemon; absent unless created | Deleting the file |
| The server's own systemd scope | Where the TV has `systemd-run`, `cleantvctl start` runs the server and its watchdog in a transient scope of their own, so that they are not stopped with the app that started them | Stopping the server |

## Firmware updates

**Block LG software updates** on the Updates tab is on by default and follows
[FW Block](https://github.com/ohmybahgosh/WEBOS-FW-BLOCK). The layers are
checked at start and every 10 minutes, and a download is looked for every 30
seconds.

| Layer | What it does |
| :---- | :----------- |
| Update check | Sets `softwareUpdateEnable` to `false` and `automaticUpdate` to `off` in LG's settings service (`support` category). The values found the first time are kept in `/var/lib/cleantv/update-block.json`. The updater can still make one check in the first half minute after a restart, and some firmware refuses to change `softwareUpdateEnable`, which the tab then shows as **Can't be changed** |
| Found updates | Deletes `/mnt/lg/cmn_data/swupdate/Image_Update_Info.xml` and `Package_Update_Info.xml`, where the updater records an update it has found |
| Update servers by name | Puts `snu.lge.com`, `nsu.lge.com`, `snu-dev.lge.com`, `su-dev.lge.com`, `su.lge.com`, `su-ssl.lge.com` and LG Remote Support's `rone-*.lge.com` names in the hosts table (below), whatever the ad blocker's level, and keeps the Homebrew Channel's own block flag, `/var/luna/preferences/webosbrew_block_updates`, set |
| Update servers by address | Adds the iptables chain `CLEANTV_UPDATES`, which drops traffic to LG's update server `156.147.69.32` and the Remote Support addresses `165.244.62.249` and `165.244.99.174`. On a kernel without packet filtering, a blackhole route to each address does the same |
| Phone apps | Bind-mounts `/var/lib/cleantv/update.interface` over the second screen gateway's `com.webos.service.update.interface`, so LG's phone apps cannot start an update. The boot hook mounts it early, before the gateway starts |
| Downloads | Cancels a download in progress through the update service's `cancelUpdate` |

Switching the block off undoes every layer: the saved settings are put back,
the phone interface is unmounted, the chain or the blackhole routes cleanTV
added are removed, the Homebrew Channel's flag is cleared and the update names
leave the hosts table.

The Homebrew Channel's **Block system updates** can be on or off: cleanTV keeps
its own setting. While cleanTV's block is on, switching the Channel's off is
undone within 30 seconds, so updates are allowed from cleanTV's Updates tab.

## Changes that last until a reboot

These are put back by the server at each start, or by the boot hook, so they
end with the first reboot after uninstalling.

| Change | What it does | Undone by |
| :----- | :----------- | :-------- |
| Ad blocker | Bind-mounts a replacement `/etc/hosts` (`/tmp/cleantv/adblock_hosts`, in RAM, rebuilt from the settings at each start), carrying over the lines other tools add to it. **Ads and tracking** blocks LG's and its partners' ad, measurement and remote diagnostics hosts; **Everything** also blocks Google's push messaging, LG's Home, ThinQ, account and push hosts and LG Channels' hosts. Names under `nextlgsdp.com` and `tv.wiselg.com` wait for a valid clock. While the table blocks the TV's country's time server, `/tmp/mfi_key_requested` with a folder `cleantv` in it is kept, so AirPlay pairing skips its key check with LG. An own list is kept in `/var/lib/cleantv/adblock_custom.json` | Choosing **Off**, while the update block is also off |
| Switched-off background services | Binds a stub that exits at once over each one's program (`/var/lib/cleantv/service-off`, or `service-off.js` for a JavaScript service), then stops any running copy; ThinQ AI's copy in its LG jail is stubbed too. Stops any found running again every five minutes | Switching them back on, or a reboot after uninstalling |
| Debugger closed to the network | Adds a firewall rule dropping port 9998 (WebAppMgr's DevTools, opened by Developer Mode) on every interface but loopback, at each start. Nothing on a TV without Developer Mode or whose kernel has no firewall | `"allowNetworkDebugger": true` in `config.json`, or `iptables -D INPUT -p tcp --dport 9998 ! -i lo -j DROP` |
| Bluetooth speaker connected | Choosing **Bluetooth** or **TV Speaker + Bluetooth** as the sound output, from the TV app or Home Assistant, first connects a paired Bluetooth speaker when no Bluetooth audio device is connected, as LG's own Bluetooth menu does. With a device chosen for [Bluetooth reconnect](../apps/tv-app.md#bluetooth), the server connects it and sets the sound output to Bluetooth after a switch-on | Disconnecting it in LG's Bluetooth menu, or a reboot; reconnect stops with **Off** |

## Changes that stay

These go through LG's own settings service and persist like any change made in
the TV's menus. Uninstalling leaves them as they are.

| Change | Note |
| :----- | :--- |
| The Privacy tab's LG settings | Screen recognition (Live Plus) and the agreements behind it, ad tracking and the advertising ID, on-screen ads and promotions, and the data the TV sends to LG, including `dbgLogUpload` and `faultLogUpload` in the `option` category, which LG's own menus have no switch for. [Screen recognition](acr.md) has the details |
| Advertising ID reset and ad cookies cleared | One-off actions through LG's services |
| Commands from Home Assistant | Power, volume, input, picture and sound settings, as LG's menus set them |
