---
title: LG webOS TV and Home Assistant over MQTT
description: "Connect a rooted LG webOS TV to Home Assistant through MQTT Discovery, with controls, telemetry and remote button events."
---

# Home Assistant

[Home Assistant](https://www.home-assistant.io/) is a popular, open-source home automation platform designed with a local-first philosophy, prioritizing privacy, reliability, and full control over your smart home ecosystem.

Native Tv bridges your rooted LG webOS TV directly into Home Assistant, transforming the TV into a fully integrated smart home device:

* **Comprehensive Telemetry & Readings**: Exposes real-time system metrics (SoC temperature, CPU and memory load), HDMI link and video signal diagnostics (resolution, frame rate, HDR/Dolby Vision, VRR, ALLM), OLED panel health (cumulative hours, pixel refresher countdowns, cycle history), and active apps.
* **Bi-directional Control**: Provides complete local control from your Home Assistant dashboard and automations — power states, input switching, volume and mute, playback controls, picture presets, screen blanking, and launching apps.
* **Remote & Cloud Control**: With [Home Assistant Cloud](https://www.nabucasa.com/) (Nabu Casa) or your own secure remote connection (WireGuard, Cloudflare Tunnel), you can securely monitor and control your TV from anywhere in the world, without exposing the TV's web dashboard or root shell directly to the internet.

Every entity published by the bridge is detailed in [Entities](home-assistant-entities.md), and triggering automations from Magic Remote button presses is covered in [Remote Button Events](home-assistant-remote-buttons.md).

---

## Why MQTT?

Home Assistant connects to local devices and bridges using standard communication protocols. Native Tv uses **MQTT** (Message Queuing Telemetry Transport), an industry-standard, lightweight, event-driven messaging protocol designed for IoT and home automation.

In this setup:

1. **The TV as Publisher & Subscriber**: The TV publishes state updates (such as power state, active input, or volume) whenever they change, and subscribes to command topics to receive actions from Home Assistant. Readings that drift rather than change, such as CPU load, network rate and temperature, are published every 30 seconds by default; the **Telemetry interval** on the Home Assistant tab sets it, and an interval saved earlier stays as it was.
2. **The MQTT Broker**: Communication flows through an **MQTT broker** — a lightweight server on your local network that relays messages between devices. The standard choice for Home Assistant is the official [Mosquitto broker add-on](https://github.com/home-assistant/addons/tree/master/mosquitto), which can be installed with a single click.
3. **Automatic MQTT Discovery**: Native Tv follows Home Assistant's **MQTT Discovery** standard. As soon as the TV connects to the broker, it publishes configuration payloads that automatically register the TV and all its sensors, switches, buttons, and select menus. No manual YAML configuration is required.

---

## Setup & Configuration

Connecting Native Tv to Home Assistant takes only a few minutes.

### Prerequisites

1. An operational Home Assistant installation.
2. An MQTT broker running on your network. If you do not have one yet:
   - In Home Assistant, navigate to **Settings** → **Add-ons** → **Add-on Store**.
   - Search for **Mosquitto broker**, install it, and start the add-on.
   - Navigate to **Settings** → **Devices & Services** and ensure the **MQTT** integration is configured (Home Assistant prompts to set it up automatically once Mosquitto is running).
3. Dedicated MQTT credentials for the TV (recommended; see [Hardening the MQTT bridge](../administration/security.md#hardening-the-mqtt-bridge)).

### Setting it up from the dashboard

1. Open the dashboard in a browser, then navigate to the **Home Assistant** tab (`/?tab=mqtt`).
2. Fill in the broker address (a host name or IP address, without `mqtt://`, a path or spaces), port (`1883`), and credentials.
3. Switch **MQTT bridge** to **On** and save.

The server saves `config.json` on the TV and restarts itself; the dashboard reconnects automatically after a few seconds. Home Assistant discovers the TV within seconds of the bridge connecting under **Settings** → **Devices & Services** → **MQTT**.

The MQTT panel displays a live connection visual between the TV and MQTT server, animating telemetry publishes, tracking reachability and round-trip ping latency automatically, and surfacing rejected credentials or unreachable hosts immediately.

### Setting it up from a config file

For setting up multiple TVs from one computer or keeping settings under version control, configure `config.json` directly:

From the repository root:

```bash
cp config.example.json native-tv/lifecycle/config.json
```

Set the broker details under `mqtt` and set `enabled` to `true`, then run `native-tv/lifecycle/deploy.sh <tv-ip>`. Leaving `device.name` and `device.model` empty lets the TV report its own model and firmware at runtime.

`deploy.sh` only installs this file if the TV does not already have one, preventing settings saved from the dashboard from being overwritten. To replace an existing configuration, edit it through the dashboard or remove `/var/lib/cleantv/config.json` first.

### Multiple TVs on the same broker

Each TV on the same broker needs a unique `topicPrefix` and `device.id`, otherwise they overwrite each other's state and disconnect each other. Both are editable from each TV's own dashboard.

For config-file deployments, `deploy.sh` checks for `native-tv/lifecycle/config.<tv-ip>.json` before falling back to `native-tv/lifecycle/config.json`, keeping per-TV settings from being overwritten by a shared file.

### Which settings live where?

The dashboard can change the broker, credentials, topic prefix and device identity — the settings that decide *where* telemetry goes.

`host`, `allowControl`, `allowPower` and `token` are file-only, apart from `host` also being set by the network choice in the TV's first-run setup. They decide *who can reach the server at all*, and a web UI able to widen its own exposure would defeat the point of setting them. `port` can also be changed under **Server and backup** → **Advanced** → **Dashboard port**. `syslog` is file-only too. `allowTileHiding`, `allowExperimentalScreensavers`, `allowNetworkDebugger`, `prometheus.enabled` and `ntp` can be set in `config.json` or from the Server tab, and `iconServer` from the Home Assistant tab ([App icons](#app-icons-for-launchers)).

Edit those in `config.json` and redeploy, or edit `/var/lib/cleantv/config.json` on the TV and restart.

`apps.hosts` is file-only as well. `apps.hosts` lists the hostnames, beyond IP addresses and `localhost`, that may be used to reach the dashboard when installing apps (e.g. `"apps": { "hosts": ["lgtv.local"] }`). `apps.repos` lists further catalogs served over HTTPS in Homebrew Channel format, which the Apps tab's **Other app catalogs** also adds to and removes from. `apps.sideload: true` allows installing from a URL or an uploaded file without a token; with a token set or from the TV itself, it is allowed already.

`fetch.ip` is file-only too: `"fetch": { "ip": "4" }` or `"6"` makes the TV's curl use that address family first. Without it, a connection that fails is retried with `-6`, then `-4`.

`allowPower` defaults to true: who on the network can use controls is decided by network exposure and `token`. Setting `"allowPower": false` hides and refuses power off, power on, and reboot, both in the dashboard and in Home Assistant.

> [!NOTE]
> Give the TV its own MQTT user with a restricted topic ACL rather than reusing the main Home Assistant credentials. See [Hardening the MQTT bridge](../administration/security.md#hardening-the-mqtt-bridge).

### Running one half without the other

The dashboard is always served: the server does not read `web.enabled`, so the file cannot switch it off. MQTT is switched separately by `mqtt.enabled`, which is off by default. For an install driven only from Home Assistant, set `host` to `127.0.0.1` so the dashboard's port is closed to the network; the TV app and MQTT keep working. A dashboard that is open on the network is an unauthenticated control endpoint unless `token` is set.

### PicCap ambient lighting

[PicCap](https://github.com/TBSniller/piccap) captures the TV's screen for a Hyperion server, which drives an ambient light behind the TV. Where PicCap is installed, the Advanced tab has a **PicCap capture** switch that starts and stops capture, and Home Assistant receives a **PicCap Capture** switch under Controls & Media. Nothing is asked of PicCap on a TV without it. Its Home Assistant entity can be switched off like any other,.

The retained state topic `<topicPrefix>/state/piccap/power` carries `ON` or `OFF`, and the command topic `<topicPrefix>/command/piccap/power` accepts `ON` or `OFF` (commands require `allowControl`). Telemetry includes the boolean `piccap.power` while PicCap answers.

### Using MQTT without Home Assistant

The bridge is a plain MQTT publisher, so any client that speaks MQTT can read it. Telemetry is published as JSON to `<topicPrefix>/telemetry`, availability to `<topicPrefix>/status`, and commands are accepted on `<topicPrefix>/command/*`.

```bash
mosquitto_sub -h <broker> -t 'lgtv/#' -v
```

Node-RED, Telegraf into InfluxDB, or scripts subscribing to that topic work the same way. The Home Assistant Discovery messages are simply ignored by non-Home Assistant clients.

---

## Entities

Once connected to the MQTT broker, Home Assistant discovers the TV as a single device. [Entities](home-assistant-entities.md) lists every one it publishes.

### Entity Selection

You can choose which entity categories are published from the **Home Assistant** tab in the dashboard (`/?tab=mqtt`), or fine-tune individual entities. When a category or entity is disabled, `cleantv` publishes an empty discovery payload so Home Assistant unregisters the entity immediately, without leaving orphaned unavailable entities.

Categories:
* **Controls & Media** (`controls`): Power, volume, mute, playback buttons, apps, and input sources.
* **OLED Care** (`oled`): Panel on-time, pixel refresher countdowns, and burn-in protections.
* **Video & HDMI Signal** (`video`): Active picture mode, dynamic range, refresh rate, VRR, ALLM, and link mode.
* **System & Telemetry** (`system`): CPU, RAM, swap, SoC temperature, network rates, and storage health.
* **Diagnostics & Settings** (`diagnostics`): Remote battery, audio format, standby LED, sleep timer, and ad blocker.

---

## PicCap

Where PicCap is installed, a **PicCap Capture** switch is discovered while PicCap answers on the TV, and removed when it stops answering or is uninstalled. It is in Controls & Media and can be switched off there. It uses `<topicPrefix>/state/piccap/power` for state and `<topicPrefix>/command/piccap/power` for control, both `ON` or `OFF`. See [PicCap](https://github.com/TBSniller/piccap) for its own setup.

---

## Multiple TVs

Each TV on the same broker needs a unique `topicPrefix` and `device.id` in its
config, otherwise they overwrite each other's state and disconnect each other.
See the README for a config example and the `deploy.sh` per-IP config lookup.

---

## App icons for launchers

Native Tv can share the TV's app icons with other devices on the network, so a dashboard or a launcher elsewhere can show the TV's apps as tiles. Home Assistant does not draw them by itself: the **Launch App** entity keeps its one icon and lists apps by name. The icons' addresses arrive as attributes of that entity, for a dashboard card or another app to use.

### Switching it on

1. Open the dashboard's **Home Assistant** tab, set **Share app icons** to **Enabled**, and select **Save & restart**.
2. The TV then serves each installed app's icon at `http://<tv-ip>:8082/icons/<appId>.png`: the dark-tile icon with the brand's logo where the [app icon set](../development/implementation.md#app-icons) has one, otherwise the icon the app ships with. Anyone on the network can fetch them, and so tell which apps are installed.

### What Home Assistant receives

Open **Launch App** (`select.lg_tv_app`) and expand **Attributes**, or find it under **Developer tools** → **States**:

* **App ids** (`app_ids`): each app's name and its app id, which stays the same when an app's title changes.
* **App icons** (`app_icons`): each app id and its icon's address, only while icons are shared.
* **App colors** (`app_colors`): each app id and the background colour the app declares, as `#rrggbb`, where it declares one.

### Adding the icons to a dashboard

1. Open a dashboard, select the pencil (**Edit dashboard**), then **Add card**.
2. Pick **Manual** at the bottom of the list, which takes the card as YAML.
3. Paste one of the cards below, change `select.lg_tv_app` to the TV's own entity if its device id is not `lg_tv`, and select **Save**.

Every installed app, with its icon and name:

```yaml
type: markdown
title: TV apps
content: >
  {% set ids = state_attr('select.lg_tv_app', 'app_ids') or {} %}
  {% set icons = state_attr('select.lg_tv_app', 'app_icons') or {} %}
  {% for name, id in ids.items() if id in icons %}
  <img src="{{ icons[id] }}" height="48" alt=""> {{ name }}
  {% endfor %}
```

A row of tiles that each open an app. Each `option` is a name from the Launch App list, and each `image` the address from **App icons**:

```yaml
type: grid
columns: 4
square: true
cards:
  - type: picture
    image: http://192.168.1.20:8082/icons/netflix.png
    tap_action:
      action: perform-action
      perform_action: select.select_option
      target:
        entity_id: select.lg_tv_app
      data:
        option: Netflix
  - type: picture
    image: http://192.168.1.20:8082/icons/youtube.leanback.v4.png
    tap_action:
      action: perform-action
      perform_action: select.select_option
      target:
        entity_id: select.lg_tv_app
      data:
        option: YouTube
```

The icons are plain `http`. A browser showing Home Assistant over `https`, as through Home Assistant Cloud, blocks them as mixed content, and the cards show no pictures there.

## Example automations

### 1. Automatically Blank Screen When Playing Music (Spotify / AirPlay)
Save OLED panel hours and eliminate burn-in risk when streaming audio:

```yaml
alias: "TV: Turn Off Screen for Music"
trigger:
  - platform: state
    entity_id: sensor.lg_tv_active_app
    to: "spotify"
    for:
      seconds: 30
condition:
  - condition: state
    entity_id: switch.lg_tv_display_panel
    state: "on"
action:
  - service: switch.turn_off
    target:
      entity_id: switch.lg_tv_display_panel
```

### 2. Dim Cinema Lighting on Dolby Vision Playback
Trigger an ambient lighting scene whenever 4K Dolby Vision playback begins:

```yaml
alias: "Cinema: Dim Lights on Dolby Vision"
trigger:
  - platform: template
    value_template: "{{ states('sensor.lg_tv_dynamic_range').startswith('Dolby Vision') }}"
action:
  - service: scene.turn_on
    target:
      entity_id: scene.movie_night
```

### 3. Display Doorbell / Security Toast on TV Screen
Display a notification directly on the TV when a doorbell rings:

```yaml
alias: "Notify TV on Doorbell"
trigger:
  - platform: state
    entity_id: binary_sensor.front_doorbell_motion
    to: "on"
action:
  - service: text.set_value
    target:
      entity_id: text.lg_tv_screen_notification
    data:
      value: "Motion detected at front door"
```

---

## Universal Media Player Setup

Home Assistant Core does not offer native MQTT discovery for `media_player` platforms. To group all the discovered volume, mute, power, playback, and source controls into a single native media player card:

The **Home Assistant configuration** card at the bottom of the Home Assistant tab on the dashboard shows this configuration, and the power switch below, with the topic prefix, device id, name and MAC address of the TV filled in, and a **Copy** button. The text below is the same for a TV with the default device id and prefix.

Add the following to `configuration.yaml`. Power uses the `LG TV` switch from [Switched off, and back on](#switched-off-and-back-on). The Universal Media Player reads the volume as 0 to 1 and the TV's **Volume** entity is 0 to 100, so a template sensor converts it (`volume_set` converts the other way).

```yaml
template:
  - sensor:
      - name: "LG TV Volume Level"
        unique_id: lg_tv_volume_level
        state: "{{ (states('number.lg_tv_volume') | float / 100) | round(2) }}"
        availability: "{{ states('number.lg_tv_volume') | is_number }}"

media_player:
  - platform: universal
    name: "LG OLED TV"
    unique_id: lg_oled_tv_media_player
    children: []
    commands:
      turn_on:
        service: switch.turn_on
        target:
          entity_id: switch.lg_tv
      turn_off:
        service: switch.turn_off
        target:
          entity_id: switch.lg_tv
      volume_up:
        service: mqtt.publish
        data:
          topic: "lgtv/command/volumeStep"
          payload: "1"
      volume_down:
        service: mqtt.publish
        data:
          topic: "lgtv/command/volumeStep"
          payload: "-1"
      volume_set:
        service: number.set_value
        target:
          entity_id: number.lg_tv_volume
        data:
          value: "{{ volume * 100 }}"
      volume_mute:
        service: switch.toggle
        target:
          entity_id: switch.lg_tv_mute
      media_play:
        service: button.press
        target:
          entity_id: button.lg_tv_play
      media_pause:
        service: button.press
        target:
          entity_id: button.lg_tv_pause
      media_play_pause:
        service: button.press
        target:
          entity_id: button.lg_tv_play_pause
      media_stop:
        service: button.press
        target:
          entity_id: button.lg_tv_stop
      select_source:
        service: select.select_option
        target:
          entity_id: select.lg_tv_input_source
        data:
          option: "{{ source }}"
    attributes:
      state: switch.lg_tv
      is_volume_muted: switch.lg_tv_mute
      volume_level: sensor.lg_tv_volume_level
      source: select.lg_tv_input_source
      source_list: select.lg_tv_input_source|options
```

---

## Switched off, and back on

When the TV is switched off, its entities stay available and show a switched-off TV: **Power** reads off, readings of what is on screen (active app, player state, video signal, HDMI details) read `Off`, and settings that still hold, such as picture mode and volume, keep theirs. While the TV is still up in Active Standby (with **Stay connected when off** on, or during panel compensation), live measurements such as SoC temperature keep reporting, once a minute rather than every 30 seconds, and controls keep working. With **Stay connected when off**, it still sleeps for five hours every night (01:00 to 06:00 unless moved under **Advanced &rarr; Nightly power-down**). Once it is asleep in standby, both are greyed out: a measurement would be stale, and nothing on the TV could act on a control. Everything goes unavailable only if the server stops while the TV is on.

A TV in standby is asleep and cannot receive commands, so it is switched back on over the network with Wake-on-LAN.

1. Turn on **Wake-on-LAN** on the TV: in the web dashboard under **Advanced &rarr; Power**, on the TV dashboard under **System &rarr; Power**, or in LG's menu under **Settings &rarr; General &rarr; Mobile TV On**. Wake-on-LAN works over Ethernet and, on most models, Wi-Fi.
2. In Home Assistant, add the **Wake on LAN** integration (**Settings &rarr; Devices &amp; services &rarr; Add integration &rarr; Wake on LAN**) with the TV's MAC address. The address is listed under **Connections** on the TV's device page in Home Assistant, and as the **MAC Address** sensor.

This creates a button that wakes the TV from standby. To make one switch that shows whether the TV is on and turns it on or off, add a template switch to `configuration.yaml`, with the TV's MAC address:

```yaml
switch:
  - platform: template
    switches:
      lg_tv:
        friendly_name: "LG TV"
        value_template: "{{ is_state('binary_sensor.lg_tv_power', 'on') }}"
        turn_on:
          # Wakes a TV that is asleep in standby.
          - action: wake_on_lan.send_magic_packet
            data:
              mac: "AA:BB:CC:DD:EE:FF"
          # Wakes a TV that is still up in Active Standby, which ignores the
          # packet above. Unavailable while the TV is asleep, hence the
          # continue_on_error.
          - action: switch.turn_on
            continue_on_error: true
            target:
              entity_id: switch.lg_tv_power_switch
        turn_off:
          - action: switch.turn_off
            target:
              entity_id: switch.lg_tv_power_switch
        icon_template: mdi:television
```

The `wake_on_lan.send_magic_packet` action needs `wake_on_lan:` in `configuration.yaml` if the integration was not added through the UI. Entity IDs start with the device id (`device.id` in `config.json`), `lg_tv` unless it is changed.
