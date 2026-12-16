---
description: "Every Home Assistant entity cleanTV publishes for an LG webOS TV over MQTT."
---

# Home Assistant entities

Every entity the TV publishes, by category. Which categories are published is set in `config.json`: see [Entity selection](home-assistant.md#entity-selection). An entity is published only where the TV reports what it needs, so the readings on an LCD, an older webOS or a TV without a given port are fewer than the tables list.

<div class="entity-tables" markdown>

## Controls & Switches
| Domain | Entity ID | Name | Description |
| :--- | :--- | :--- | :--- |
| `switch` | `switch.lg_tv_display_panel` | OLED Display Panel | Blanks/turns off OLED panel while audio plays |
| `switch` | `switch.lg_tv_mute` | Mute | Toggle audio mute. Unavailable over optical. Over Bluetooth it presses the remote's mute key, which silences the speaker |
| `switch` | `switch.lg_tv_pixel_refresher_schedule` | Schedule Pixel Refresher | Schedule/cancel 1-hour calibration for next standby; OLED TVs only |
| `switch` | `switch.lg_tv_ad_blocker` | Ad & Telemetry Blocker | On-TV `/etc/hosts` blackhole for LG ad/tracking domains. On is the Ads and tracking level; Everything is chosen in the TV app, and shows as on |
| `switch` | `switch.lg_tv_piccap` | PicCap Capture | PicCap's screen capture for an ambient light, where PicCap is installed and answering |
| `switch` | `switch.lg_tv_standby_light` | Standby LED | Toggle standby front indicator LED |
| `switch` | `switch.lg_tv_logo_light` | Logo Light | Toggle front illuminated TV logo |
| `number` | `number.lg_tv_volume` | Volume | Volume slider (0–100). Unavailable when the level is set on an external sound device |
| `select` | `select.lg_tv_input` | Input | What to put on screen, in one list: the HDMI inputs with a device plugged in (by the names given them on the TV), Live TV, the installed apps for watching and listening (LG's own utilities, cleanTV and the Homebrew Channel left out), then Home. Each appears once; an app whose name is taken shows its ID in brackets. The list follows apps installed and devices plugged in, within 10 minutes while the TV is on. Shows the app or input on screen, or unknown for anything not listed. The `app_ids` attribute maps each option to its app ID |
| `select` | `select.lg_tv_picture_mode` | Picture Mode | Switch profiles (ISF Dark/Bright, Cinema, Game, Standard) |
| `select` | `select.lg_tv_energy_saving` | Energy Saving Step | `auto`, `off`, `min`, `med`, `max`, `screen_off` |
| `select` | `select.lg_tv_sound_output` | Sound Output | Switch outputs (TV Speaker, HDMI ARC, Optical, Headphone) |
| `select` | `select.lg_tv_sleep_timer` | Sleep Timer | Off, 10, 30, 60, 90, 120 minutes |
| `switch` | `switch.lg_tv_on_timer` | On Timer | LG's On Timer, with its time and repeat days as attributes. The time and days are set in LG's menu |
| `switch` | `switch.lg_tv_off_timer` | Off Timer | LG's Off Timer, with its time and repeat days as attributes. The time and days are set in LG's menu |
| `button` | `button.lg_tv_volume_up` | Volume Up | *Disabled by default.* One step up, as the remote's key; reaches an HDMI ARC/eARC receiver that takes no set level. Unavailable over optical |
| `button` | `button.lg_tv_volume_down` | Volume Down | *Disabled by default.* One step down, as the remote's key. Unavailable over optical |
| `button` | `button.lg_tv_remote_up` | Remote Up | *Disabled by default.* Presses Up on the remote |
| `button` | `button.lg_tv_remote_down` | Remote Down | *Disabled by default.* Presses Down on the remote |
| `button` | `button.lg_tv_remote_left` | Remote Left | *Disabled by default.* Presses Left on the remote |
| `button` | `button.lg_tv_remote_right` | Remote Right | *Disabled by default.* Presses Right on the remote |
| `button` | `button.lg_tv_remote_ok` | Remote OK | *Disabled by default.* Presses OK on the remote |
| `button` | `button.lg_tv_remote_back` | Remote Back | *Disabled by default.* Presses Back on the remote |
| `button` | `button.lg_tv_remote_home` | Remote Home | *Disabled by default.* Presses Home on the remote |
| `event` | `event.lg_tv_remote_button` | Remote Button | Fires when a color button, a streaming button, Movies, Alexa, Google Assistant or the microphone is pressed on the remote ([event types](home-assistant-remote-buttons.md#home-assistant-entity)) |
| `button` | `button.lg_tv_play` | Play | Resume media playback |
| `button` | `button.lg_tv_pause` | Pause | Pause media playback |
| `button` | `button.lg_tv_play_pause` | Play / Pause | Toggle media playback |
| `button` | `button.lg_tv_stop` | Stop | Stop media playback |
| `button` | `button.lg_tv_rewind` | Rewind | Presses Rewind on the remote |
| `button` | `button.lg_tv_fast_forward` | Fast Forward | Presses Fast Forward on the remote |
| `switch` | `switch.lg_tv_oled_screen_shift` | OLED Screen Shift | Pixel orbiting, on OLED TVs |
| `select` | `select.lg_tv_oled_logo_dimming` | OLED Logo Dimming | Local logo dimming: Off, Light, High; OLED TVs only |
| `button` | `button.lg_tv_screensaver` | Start Screensaver | Starts the webOS screensaver, or dismisses one that is showing. Where the TV refuses the request, it opens the screen saver itself, except while something is playing full screen or playback cannot be checked |
| `text` | `text.lg_tv_screen_notification` | Screen Notification | Send custom toast messages to TV screen |
| `button` | `button.lg_tv_restart` | Restart TV | Reboots the TV (not published when `allowPower` is false) |
| `switch` | `switch.lg_tv_power_switch` | TV Power | On while the TV is on, as `binary_sensor.lg_tv_power`. Off powers the TV off; on turns it back on from Active Standby, while it is still finishing panel compensation. In plain standby the bridge is offline, and Wake on LAN wakes the TV ([setup](home-assistant.md)). Not published when `allowPower` is false |
| `binary_sensor` | `binary_sensor.lg_tv_screen_saver_active` | Screen Saver | Whether a screen saver is on screen now |
| `binary_sensor` | `binary_sensor.lg_tv_power` | Power | On while the TV is on, off while it is switched off or in standby |

Playback reaches an HDMI source over CEC, where the TV has only one key for both halves of play/pause. Pause and Play / Pause behave as expected there; Play toggles rather than only resuming. On the built-in apps all four are exact.

## Status

Each area of the TV is one entity whose state reads at a glance, with the
details as its attributes. An attribute is present only where the TV reports
it, so an LCD, an older webOS or a TV without a given port lists fewer.

| Domain | Entity ID | Name | Description |
| :--- | :--- | :--- | :--- |
| `sensor` | `sensor.lg_tv_display_health` | Display Health | `ok`, `maintenance due` or `attention`. On an LCD it reads `ok`, with the backlight and dimming as attributes |
| `sensor` | `sensor.lg_tv_system_health` | System Health | `ok` or `warning`, with the processor, memory, storage, network and remote as attributes |
| `sensor` | `sensor.lg_tv_video_signal` | Video Signal | HDMI resolution and refresh rate (e.g. `3840x2160 @ 120Hz`), `Internal / Standby` for an app, `Off` while the TV is off |
| `sensor` | `sensor.lg_tv_audio` | Audio | Output the audio service is driving (e.g. *HDMI ARC*, *Headphone / AUX*) |
| `sensor` | `sensor.lg_tv_play_state` | Player State | State of the TV's own media pipeline (`playing`, `paused`, `stopped`), `idle` with nothing playing, `Off` while the TV is off. Its `app` and `app_id` attributes name what is on screen |
| `sensor` | `sensor.lg_tv_watch_time` | Watch Time Today | Minutes the screen has been on since the TV's local midnight, not counting time with the panel off or a screen saver showing (`min`). Needs the watch history |
| `number` | `number.lg_tv_oled_light` | OLED Light | Sets the current picture mode's OLED Light (`0-100`); it sets the backlight on an LCD, where the entity is named Backlight |

Display Health reads `maintenance due` while a compensation or Pixel
Refresher cycle is overdue, and `attention` once the panel has recorded a
failed compensation; its `reasons` attribute says which. LG runs those cycles
in standby, so a long evening of viewing can show one as due until the TV is
next switched off. System Health reads `warning` when the SoC is above 80 °C,
app storage is under 10 % free, the flash reports wear past 90 % or a state
other than `Normal`, or the remote's battery is under 15 %; `reasons` lists
them too.

The OLED counters are read every 30 minutes while the TV is on and once as it
goes off, and kept on the TV between starts, so they show while it is off.
While the TV is off nothing but its power state is read, and the other
attributes keep their last values.

### Attributes

| Entity | Attribute | Meaning |
| :--- | :--- | :--- |
| Display Health | `panel_hours` | Total operating hours of the panel (OLED) |
| | `hours_since_compensation`, `hours_until_compensation`, `compensation_interval_hours` | The short compensation cycle LG runs about every 4 hours of use (OLED) |
| | `compensation_status`, `compensation_cycles` | `Idle` or `Running`, and the cycles completed (OLED) |
| | `hours_since_refresher`, `hours_until_refresher`, `refresher_interval_hours` | The Pixel Refresher, about every 2,000 hours (OLED) |
| | `refresher_status`, `refresher_cycles` | `Idle`, `Scheduled` or `Running`, and the cycles completed (OLED) |
| | `gsr_stress_count` | Static-image stress events Global Stress Reduction has counted (OLED) |
| | `compensation_failures` | Compensation failures the panel has recorded (OLED) |
| | `asbl_protection`, `gsr_protection` | Whether Auto Static Brightness Limiter and Global Stress Reduction are on (OLED) |
| | `oled_light` or `backlight` | The current picture mode's OLED Light, or the backlight on an LCD |
| | `panel_dimming` | Local dimming state (LCD) |
| | `ambient_light_lux` | Room illuminance, where the TV has a light sensor |
| | `cell_type`, `tcon_firmware` | Panel cell identification and timing controller firmware (OLED) |
| | `reasons` | Why the state is not `ok` |
| System Health | `soc_temperature` | Processor temperature (°C) |
| | `cpu_load` | Share of the whole processor in use since the last update (%); parked cores count as idle |
| | `gpu_clock_mhz` | GPU frequency |
| | `memory_used_pct`, `swap_used_pct` | RAM and swap in use (%) |
| | `storage_free_gb`, `storage_free_pct` | Free space on `/media/developer` |
| | `flash_health`, `flash_wear`, `flash_life_used` | eMMC end-of-life state (`Normal`, `Warning`, `Urgent`) and LG's wear bands (e.g. `0-10%`) |
| | `boot_time` | When the processor last booted; standby does not reset it on a TV that stays up in standby |
| | `remote_battery` | Magic Remote battery (%), read when the remote is first used after the TV starts |
| | `wifi_signal_dbm`, `download_kbps`, `upload_kbps` | Wi-Fi signal and network throughput |
| | `reasons` | Why the state is `warning` |
| Video Signal | `input` | The app or input on screen |
| | `link_mode`, `chroma`, `hdcp`, `allm`, `vrr` | The HDMI 2.1 link: rate (e.g. `FRL 48 Gbps`), chroma format, HDCP version, Auto Low Latency Mode and Variable Refresh Rate. An HDMI 2.0 port reports none of them |
| | `color_space`, `hdr_format`, `dynamic_range` | Colour space (e.g. `BT.2020`), the picture engine's HDR mode and **Dolby Vision**, **HDR**, **Technicolor HDR** or **SDR** |
| | `picture_mode` | Current profile (e.g. *Dolby Vision Cinema*, *Game*) |
| Audio | `sound_format`, `codec`, `immersive` | Format of the sound the app or input on screen sends (e.g. *Dolby Digital Plus · Dolby Atmos*), `None` with none |
| | `sound_mode`, `output`, `bluetooth_audio` | LG's sound mode, the chosen output and whether a Bluetooth audio device is connected |
| Player State | `app`, `app_id` | The app or input on screen, by name and by LG's app ID |
| Watch Time Today | `week_minutes` | The same over today and the six days before it |
| | `top_app_today`, `apps_today` | The app or input on screen longest today, and minutes per app or input |

The TV's model, firmware, SoC and network address are on the device itself
in Home Assistant, and the server version is its origin.

## LG settings

The TV's own settings, as switches, selects and numbers. Each is published only on TVs that have it: a webOS 4 TV has no Game Optimizer, eARC or Bluetooth speaker mode, for example. Those marked disabled by default appear under the device's configuration and can be enabled in Home Assistant. An HDMI input's own settings, such as Deep Colour, are not published: LG changes them only while that input is on screen.

| Domain | Entity ID | Name | Description |
| :--- | :--- | :--- | :--- |
| `select` | `select.lg_tv_sound_mode` | Sound Mode | The TV's sound mode, from the modes it offers (AI Sound Pro, Standard, Cinema, and so on). TV speakers only |
| `switch` | `switch.lg_tv_bluetooth_speaker_mode` | Bluetooth Speaker Mode | Lets phones in range play music through the TV, even while it is off |
| `switch` | `switch.lg_tv_simplink` | SIMPLINK (HDMI-CEC) | Lets the TV remote control devices connected over HDMI |
| `switch` | `switch.lg_tv_auto_power_sync` | Auto Power Sync | Switching the TV off switches connected devices off, and a device switching on switches the TV on |
| `select` | `select.lg_tv_game_genre` | Game Genre | Game Optimizer genre: Standard, First-person shooter, Role-playing, Real-time strategy, Sports or User |
| `select` | `select.lg_tv_prevent_input_delay` | Prevent Input Delay | Game Optimizer input lag reduction: Standard or Boost |
| `switch` | `switch.lg_tv_allm_setting` | ALLM | Whether the TV switches to low-latency mode when a device starts a game |
| `select` | `select.lg_tv_digital_sound_output` | Digital Sound Output | *Disabled by default.* Auto, PCM or Pass Through, where the TV offers them |
| `number` | `number.lg_tv_balance` | Balance | *Disabled by default.* Left and right TV speaker balance, -50 to 50 |
| `switch` | `switch.lg_tv_automatic_volume` | Automatic Volume | *Disabled by default.* Keeps the volume level when switching channels |
| `switch` | `switch.lg_tv_earc` | eARC | *Disabled by default.* Lossless and Dolby Atmos audio to an eARC soundbar or receiver |
| `switch` | `switch.lg_tv_ip_control` | IP Control | *Disabled by default.* LG's own network control protocol |
| `switch` | `switch.lg_tv_vrr_gsync` | VRR & G-Sync | *Disabled by default.* Variable refresh rate, for the game input in use |
| `switch` | `switch.lg_tv_freesync_premium` | AMD FreeSync Premium | *Disabled by default.* AMD's variable refresh rate, for the game input in use |
| `select` | `select.lg_tv_dark_room_mode` | Dark Room Mode | *Disabled by default.* Off, Level 1 or Level 2 |
| `number` | `number.lg_tv_black_stabilizer` | Black Stabilizer | *Disabled by default.* 0 to 20, for the game input and genre in use |
| `number` | `number.lg_tv_white_stabilizer` | White Stabilizer | *Disabled by default.* 0 to 20, for the game input and genre in use |
| `switch` | `switch.lg_tv_ai_game_sound` | AI Game Sound | *Disabled by default.* Sound tuned to the game being played |
| `switch` | `switch.lg_tv_screen_saver_ads` | Screen Saver Ads | *Disabled by default.* Adverts some apps show in the screen saver |
| `switch` | `switch.lg_tv_home_sponsored_tiles` | Sponsored Tiles on Home | *Disabled by default.* Adverts marked Sponsored on the Home screen |
| `switch` | `switch.lg_tv_home_recommendations` | Recommendations on Home | *Disabled by default.* Recommended programmes and films on the Home screen |
| `switch` | `switch.lg_tv_ads_while_watching` | Ads While Watching | *Disabled by default.* Adverts and offers shown over what is on screen, with Live Plus on |
| `switch` | `switch.lg_tv_smart_tips` | Smart Tips | *Disabled by default.* Feature suggestions that pop up while watching |
| `switch` | `switch.lg_tv_smart_tips_in_settings` | Smart Tips in Settings | *Disabled by default.* Suggested settings in LG's Settings menu |

</div>
