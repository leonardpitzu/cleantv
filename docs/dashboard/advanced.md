---
description: "Advanced controls for an LG webOS TV: stay connected while the TV is off, power and standby settings, switch off when idle, a volume ceiling, and system settings LG places several menus deep."
---

# Advanced Controls

The **Advanced** tab of the **Settings** section, `/?tab=advanced`, surfaces system settings that LG places several menus deep. Settings are grouped by category and appear only on TV models that support them. On the TV itself, they are located under **System**.

## Power and standby

### Staying connected while the TV is off

Switched off, an LG TV sleeps within a couple of minutes, and the dashboard and Home Assistant bridge sleep with it. On TVs that have LG's Always-on setting, **Stay connected when off** keeps the TV on the network with the screen dark instead: the dashboard keeps answering, Home Assistant keeps its readings and controls, and either can switch the TV back on.

The cost is power. On an OLED42C24LA it draws about 12 W while off (11.9 to 12.5 W measured), against almost nothing in normal standby. cleanTV running makes effectively no difference: with it stopped, the draw was the same.

LG added this low-power awake state with its 2022 TVs (webOS 7). Older TVs can only stay awake in the state they pass through while switching off, which drew about 37 W on an OLED65B8SLC (webOS 4), so they are not offered the switch.

It does not hold all night. For five hours every night, 01:00 to 06:00 unless changed, LG suspends Always-on, and a TV switched off during those hours sleeps fully. It is offline until they end or it is switched on: the dashboard does not answer, and Home Assistant shows it asleep. LG fixes the length at five hours; **Nightly power-down**, next to the switch, moves them to hours the TV is not used.

The switch is under **Advanced &rarr; Power** in the web dashboard and **System &rarr; Power** on the TV, and setup offers it as its last question. TVs without the setting, such as webOS 4 models, do not show it; Wake-on-LAN still wakes them from standby.

### Quick Boot

Switching off puts the TV into a light sleep rather than shutting it down completely, so it starts up faster. LG calls this Quick Start+.

### Wake-on-LAN

Lets Home Assistant, a mobile app, or another network device switch the TV on from deep sleep using a Wake-on-LAN magic packet. LG refers to this as Mobile TV On.

### Always Ready

On TVs that support LG's Always Ready feature, the **Always Ready** switch makes the TV show LG's Always Ready screen (such as a clock or artwork) when switched off with the remote, instead of going dark.

It is close to being on: an OLED42C24LA draws 31 W showing the clock. The dashboard and Home Assistant report the TV as switched off while it is active. The setting takes effect the next time the TV is switched off. The first time, webOS requests OK on the remote. Home turns the TV back on from the clock; the power button switches it fully off.

### On and Off Timers

LG's On Timer and Off Timer switch the TV on or off at a scheduled time, once or on chosen days of the week. Both are configured under **Advanced &rarr; Power** in the web dashboard, with the time and days. The TV dashboard shows them under **System &rarr; Power** and switches them on and off; the specific time and days are configured from a browser.

A TV switched on by the On Timer shuts back off after two hours without a button press, provided LG's automatic shutoff setting is enabled. On webOS 6 and later, an On Timer set to Live TV with no channel tuned turns the TV on to Home instead when triggered here.

## Switch off when idle

**Advanced &rarr; Switch off when idle** switches the TV off after it has sat idle for the time chosen: 15 minutes, 30 minutes, then every hour from 1 to 8 hours, or off (the default). The same row is on the TV app's **System** section, under **Timers**.

The TV counts as idle while it is on and none of these has happened for that long: a key pressed on the remote, another app or input, the volume changed, the TV waking up from standby or a switched-off screen. The screen saver ending is not counted on its own, since the warning toast ends it too; a key that ends it is. Anything the TV's own player is playing counts as activity, so a film in a streaming app keeps it on. An HDMI input is never switched off, because the TV cannot see what a console or a box is doing there. A minute before, a toast says the TV is about to switch off; any key keeps it on and the count starts again. The server sees the remote's presses only where the TV passes them on; on a remote whose presses it cannot see, only the changes above count.

The time is `screenTime.idleMinutes` in `config.json`. Switching off needs `allowControl` and `allowPower` (see [Security](../administration/security.md)), and the row is disabled without them. It does not need watch time.

## Screen time

Limits on how long the screen is on each day, under **Advanced &rarr; Screen time**:

* **Daily limit:** the screen time allowed in a day, from midnight on the TV's clock.
* **Bedtime:** two times between which the TV is kept off. A window that ends earlier than it starts runs past midnight.
* **App and input limits:** minutes a day for one app or input, picked from those watched in the last 30 days.

The TV shows a toast five minutes before a limit and another when it is reached. A minute later it does what is chosen for that limit: for the daily limit and bedtime, switch the TV off, turn the screen off or only warn; for an app or input, go to Home, switch the TV off, turn the screen off or only warn. webOS 3 to 5 have no Home screen of their own, only LG's ribbon over what is playing, so there an app's limit switches the TV off instead of going to Home. A TV switched back on after its limit, or during bedtime, gets the same toast and minute again, except where the limit switched it off that day, or in that bedtime: then the toast is followed by the screen going off, and the TV switches off 5 minutes later, which leaves time to change the limit in cleanTV. Only warn shows each toast once a day.

The limits are counted by [watch time](metrics.md#watch-time), so they apply only while it is on in the Server tab, and once the TV's clock is set. Time with the screen off or LG's screen saver showing is not counted, and nothing is done while it is off. Switching the TV off needs `allowPower`, which is on unless `config.json` turns it off. A limit set in `config.json` (`screenTime`) that is not in a list is kept and shown.

## Volume ceiling

**Advanced &rarr; Volume ceiling** keeps the TV's volume at or under a maximum, whoever sets it: the remote's volume keys, an app, the dashboard or Home Assistant. When the volume goes over, the server sets it back to the maximum within a moment.

* **Maximum volume:** 5 to 100 in steps of 5 on the page, and any whole number from 0 to 100 in `config.json`; 100 is no limit.
* **Night limit:** a lower maximum (0, silent, to 100) between two times on the TV's clock. A window that ends earlier than it starts runs past midnight, and clearing either time turns it off. It applies once the TV's clock is set, and the lower of the two limits holds.
* **Start-up volume:** a volume set when the TV is switched on, or when the server starts with the TV. It never goes over the maximum, and it is left alone by default.

A restart of the server alone, on a TV that has been on for some time, does not change the volume. The ceiling cannot hold a volume the TV does not set itself: with sound on an external device, such as optical or an HDMI ARC receiver that sets its own level, LG refuses a set volume, and the server stops asking for five minutes after each refusal. It needs `allowControl`, which is on unless `config.json` turns it off (see [Security](../administration/security.md)); without it the settings can be read but not changed.

The settings are the `volumeCeiling` section of `config.json`: `enabled`, `maxVolume`, `nightMaxVolume`, `nightStart`, `nightEnd` and `startupVolume` (-1 for none). A [settings backup](server.md) carries them. A change made through the volume slider on the Overview still takes effect, then is set back if it is over the maximum.

## System updates

* **Block TV software updates:** Stops the TV installing LG's system updates, which can take away the access cleanTV runs with. Homebrew app catalog updates are unaffected.

## Display and ambient light

* **LG logo:** Controls whether the LG logo animation displays during power-on and power-off (LG Logo Display).
* **Ambient light (PicCap):** When PicCap is installed, captures on-screen content and streams it to a Hyperion server to drive ambient backlighting behind the TV. Turning it off stops video capture and the ambient lighting with it. See [PicCap](https://github.com/TBSniller/piccap) for its own setup.

## Sound

Hold the TV's advanced audio settings, including sound output, sound mode, digital sound output format, balance, automatic volume leveling, eARC, and Bluetooth speaker mode. Sound mode and balance apply to the internal TV speakers only.

## HDMI inputs

Per-port settings for HDMI Deep Colour (extended bandwidth for 4K HDR) and audio input format (Bitstream or PCM). In accordance with webOS design, an HDMI input's settings can be adjusted only while that specific input is actively displayed on screen.

## Devices and connectivity

* **SIMPLINK (HDMI-CEC):** Enables CEC control and auto power synchronization with connected devices over HDMI.
* **IP control:** Enables external IP control protocol support.
* **Auto device detection:** Finds devices the TV can show on its Home Dashboard and control, from set-top boxes to smart lights, plugs, and switches. On newer webOS versions, the TV looks up every address on the home network each time it boots, which local network ad blockers (such as Pi-hole) record as hundreds of requests. Turning this off stops the boot scans completely.

LG's device detection also looks up every address on the home network when the TV's Home Hub looks for devices, and on some TVs every 5 minutes even with Auto device detection off. cleanTV has no switch for these lookups. Releases up to 0.124.0 had **Answer device scans on the TV**, which named each address as itself in the TV's hosts table, but LG's device scan sends its lookups to the TV's DNS relay without reading that table, so it changed nothing. Holding LG's scanner down does stop the lookups, but it is also universal control's IR blaster, and a set-top box controlled from the Magic Remote stopped answering with it held down, so cleanTV does not offer that either. Both findings are Glasshouse's measurements, in [LG's device scans](../development/tv-research.md#lgs-device-scans-webos-922-c2).

## Front lights

* **Standby light:** Toggles the red standby indicator LED located on the front bezel of the TV.

![Advanced tab: Power & standby, System updates with Block TV software updates, Switch off when idle, and Screen time with its daily limit and bedtime](../screenshots/advanced.png)

*The top of the Advanced tab; the sound, HDMI, device and light settings follow below it.*

