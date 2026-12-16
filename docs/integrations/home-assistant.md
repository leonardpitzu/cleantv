---
title: LG webOS TV and Home Assistant over MQTT
description: "Connect a rooted LG webOS TV to Home Assistant through MQTT Discovery, with controls, telemetry and remote button events."
---

# Home Assistant

[Home Assistant](https://www.home-assistant.io/) is a popular, open-source home automation platform designed with a local-first philosophy, prioritizing privacy, reliability, and full control over your smart home ecosystem.

cleanTV bridges your rooted LG webOS TV directly into Home Assistant, transforming the TV into a fully integrated smart home device:

* **Comprehensive Telemetry & Readings**: Exposes real-time system metrics (SoC temperature, CPU and memory load), HDMI link and video signal diagnostics (resolution, frame rate, HDR/Dolby Vision, VRR, ALLM), OLED panel health (cumulative hours, pixel refresher countdowns, cycle history), and active apps.
* **Bi-directional Control**: Provides complete local control from your Home Assistant dashboard and automations — power states, input switching, volume and mute, playback controls, picture presets, screen blanking, and launching apps.
* **Remote & Cloud Control**: With [Home Assistant Cloud](https://www.nabucasa.com/) (Nabu Casa) or your own secure remote connection (WireGuard, Cloudflare Tunnel), you can securely monitor and control your TV from anywhere in the world, without exposing the TV's root shell to the internet.

Every entity published by the bridge is detailed in [Entities](home-assistant-entities.md), and triggering automations from Magic Remote button presses is covered in [Remote Button Events](home-assistant-remote-buttons.md).

---

## Why MQTT?

Home Assistant connects to local devices and bridges using standard communication protocols. cleanTV uses **MQTT** (Message Queuing Telemetry Transport), an industry-standard, lightweight, event-driven messaging protocol designed for IoT and home automation.

In this setup:

1. **The TV as Publisher & Subscriber**: The TV publishes state updates (such as power state, active input, or volume) whenever they change, and subscribes to command topics to receive actions from Home Assistant. Readings that drift rather than change, such as CPU load, network rate and temperature, are published every 30 seconds by default; `mqtt.telemetryIntervalMs` in `config.json` sets it.
2. **The MQTT Broker**: Communication flows through an **MQTT broker** — a lightweight server on your local network that relays messages between devices. The standard choice for Home Assistant is the official [Mosquitto broker add-on](https://github.com/home-assistant/addons/tree/master/mosquitto), which can be installed with a single click.
3. **Automatic MQTT Discovery**: cleanTV follows Home Assistant's **MQTT Discovery** standard. As soon as the TV connects to the broker, it publishes configuration payloads that automatically register the TV and all its sensors, switches, buttons, and select menus. No manual YAML configuration is required.

---

## Setup & Configuration

Connecting cleanTV to Home Assistant takes only a few minutes.

### Prerequisites

1. An operational Home Assistant installation.
2. An MQTT broker running on your network. If you do not have one yet:
   - In Home Assistant, navigate to **Settings** → **Add-ons** → **Add-on Store**.
   - Search for **Mosquitto broker**, install it, and start the add-on.
   - Navigate to **Settings** → **Devices & Services** and ensure the **MQTT** integration is configured (Home Assistant prompts to set it up automatically once Mosquitto is running).
3. Dedicated MQTT credentials for the TV (recommended; see [Hardening the MQTT bridge](../administration/security.md#hardening-the-mqtt-bridge)).

### Setting it up from the TV app

1. Open the cleanTV app on the TV and go to the **MQTT** tab.
2. Fill in the broker address (a host name or IP address, without `mqtt://`, a path or spaces), the port (empty for `1883`, or `8883` with TLS) and the credentials.
3. Switch **Publish to an MQTT broker** on and press **Save and restart**.

The server saves `config.json` on the TV and restarts itself. Home Assistant discovers the TV within seconds of the bridge connecting, under **Settings** → **Devices & Services** → **MQTT**.

### Setting it up from a config file

For setting up multiple TVs from one computer or keeping settings under version control, configure `config.json` directly:

From the repository root:

```bash
cp config.example.json cleantv/lifecycle/config.json
```

Set the broker details under `mqtt` and set `enabled` to `true`, then run `cleantv/lifecycle/deploy.sh <tv-ip>`. Leaving `device.name` and `device.model` empty lets the TV report its own model and firmware at runtime.

`deploy.sh` only installs this file if the TV does not already have one, so settings saved on the TV are not overwritten. To replace an existing configuration, set it on the MQTT tab or remove `/var/lib/cleantv/config.json` first.

### Multiple TVs on the same broker

Each TV on the same broker needs a unique `topicPrefix` and `device.id`, otherwise they overwrite each other's state and disconnect each other. Both are on each TV's MQTT tab.

For config-file deployments, `deploy.sh` checks for `cleantv/lifecycle/config.<tv-ip>.json` before falling back to `cleantv/lifecycle/config.json`, keeping per-TV settings from being overwritten by a shared file.

### Which settings live where?

The MQTT tab sets the broker, the credentials, the topic and discovery prefixes and the device identity. Everything else is set in `/var/lib/cleantv/config.json` on the TV, followed by a restart ([Configuration](../getting-started/install.md#configuration)). Setting `"allowPower": false` hides and refuses power off, power on and reboot in Home Assistant; `"allowControl": false` refuses every command.

> [!NOTE]
> Give the TV its own MQTT user with a restricted topic ACL rather than reusing the main Home Assistant credentials. See [Hardening the MQTT bridge](../administration/security.md#hardening-the-mqtt-bridge).

### PicCap ambient lighting

[PicCap](https://github.com/TBSniller/piccap) captures the TV's screen for a Hyperion server, which drives an ambient light behind the TV. Where PicCap is installed, Home Assistant receives a **PicCap Capture** switch under Controls & Media. Nothing is asked of PicCap on a TV without it. Its entity can be switched off like any other.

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

The categories published are chosen under `mqtt.entities` in `config.json`: each category is `true` or `false`, and `disabled` lists single entity ids to leave out. When a category or entity is disabled, `cleantv` publishes an empty discovery payload so Home Assistant unregisters the entity immediately, without leaving orphaned unavailable entities.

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
[Configuration](../getting-started/install.md#configuration) has the keys, and `deploy.sh` picks a per-TV `config.<tv-ip>.json` when one exists.

---

## Example automations

### 1. Automatically Blank Screen When Playing Music (Spotify / AirPlay)
Save OLED panel hours and eliminate burn-in risk when streaming audio:

```yaml
alias: "TV: Turn Off Screen for Music"
trigger:
  - platform: state
    entity_id: sensor.lg_tv_play_state
    attribute: app
    to: "Spotify"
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
    value_template: "{{ state_attr('sensor.lg_tv_video_signal', 'dynamic_range') == 'Dolby Vision' }}"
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

The configuration below is for a TV with the default device id and prefix.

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

When the TV is switched off, its entities stay available and show a switched-off TV: **Power** reads off, readings of what is on screen (active app, player state, video signal, HDMI details) read `Off`, and settings that still hold, such as picture mode and volume, keep theirs. While the TV is still up in Active Standby (with LG's Always Ready or Quick Start+ keeping it up, or during panel compensation), live measurements such as SoC temperature keep reporting, once a minute rather than every 30 seconds, and controls keep working. Once it is asleep in standby, both are greyed out: a measurement would be stale, and nothing on the TV could act on a control. Everything goes unavailable only if the server stops while the TV is on.

A TV in standby is asleep and cannot receive commands, so it is switched back on over the network with Wake-on-LAN.

1. Turn on **Wake-on-LAN** on the TV, in LG's menu under **Settings &rarr; General &rarr; Mobile TV On**. Wake-on-LAN works over Ethernet and, on most models, Wi-Fi.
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
