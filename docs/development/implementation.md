# Internals

How this works on the inside, and the platform quirks that shaped it. Nothing
here is needed to use the project - see [Installing](../getting-started/install.md) and [the dashboard](../dashboard/index.md) for that.

---

The C++ TV client under [`native-tv/`](https://github.com/ihtisham1211/native-tv/blob/main/native-tv/README.md) draws its TV
screens with OpenGL ES 2 and SDL2. Its domain/presentation modules use semantic
operations through an asynchronous service interface; a transitional HTTP
adapter maps those operations to this server's HTTP API. The
[native architecture](https://github.com/ihtisham1211/native-tv/blob/main/native-tv/ARCHITECTURE.md) defines the module
boundaries. The server itself is the C++ `cleantv-daemon`; no Node runs on the TV.

## Architecture

```
                  ┌─────────────────────────────────────────┐
                  │          LG webOS TV (Rooted)           │
                  │           (cleantv-daemon)           │
                  │  ┌───────────────────┐ ┌─────────────┐  │
                  │  │ HTTP Dashboard UI │ │  MiniMQTT   │  │
                  │  │ (Port 8080)       │ │  Client     │  │
                  │  └─────────┬─────────┘ └──────┬──────┘  │
                  │            │                  │         │
                  │            ▼                  ▼         │
                  │   In-Flight Concurrency Mutex & Caching │
                  │            │                  │         │
                  │            ▼                  ▼         │
                  │    Spawned luna-send -w 2000 children   │
                  │      webOS Luna Bus & /proc telemetry   │
                  └───────────────────────────────┬─────────┘
                                                  │
                                    MQTT TCP 1883 │ (Telemetry + Controls)
                                                  ▼
                  ┌─────────────────────────────────────────┐
                  │          MQTT Broker / Mosquitto        │
                  └───────────────────────┬─────────────────┘
                                          │
                                          ▼
                  ┌─────────────────────────────────────────┐
                  │              Home Assistant             │
                  │      (Auto-Discovered Entities)         │
                  └─────────────────────────────────────────┘
```

### High-Stability Process Execution
Older Linux kernels can hit process deadlocks or child leaks when a shell is spawned frequently without timeout parameters.

The daemon (`child_process`, `luna`) avoids this with:
1. **Direct spawn**: Runs `/usr/bin/luna-send` directly with zero shell overhead, one child start at a time with a short gap between starts.
2. **Internal Daemon Timeout**: Luna calls use `-w 2000` to prevent orphaned background processes if a system bus stalls.
3. **In-Flight Concurrency Mutex**: If multiple HTTP pollers or MQTT intervals request stats simultaneously, they are coalesced into a single collection.
4. **Memory Caching**: Telemetry is cached for 0.4 seconds (the TV's Live screen asks twice a second), delivering sub-20ms HTTP responses with zero subprocess spawning during rapid UI updates. Behind it, the foreground app, power and the volume are taken from the last answer of their live subscription, with no `luna-send` of their own. The reads a subscription keeps current (the sound output, its settings and Bluetooth for 60 s to 5 minutes, power for 30 s when its answer is not to hand, picture settings and modes for 30 s) are dropped when it reports a change, and keep their old short lifetimes (4 to 15 s, power not cached) while it is not delivering. The owner's settings (lights, Wake on LAN, LG logo, device detection, Always Ready) are kept 5 minutes while the foreground-app subscription delivers, because leaving LG's Settings app drops them, and 60 s otherwise; the Wi-Fi name and the input names 5 minutes; the app list 10 minutes, dropped by an install, a removal or another app coming to the front; and the OLED readings 2 minutes, the panel hours 5. Every control from the dashboard or MQTT drops all of it. LG's settings rows are kept for 2 minutes, and dropped by a control or a source or sound change.
5. **Deterministic MQTT Client Session**: Uses a static client ID and periodic availability reaffirmation so TV reboots or network reconnects never leave entities trapped in an "Unavailable" state.
6. **Workers for subscriptions**: Each live Luna subscription holds one blocking worker for as long as it runs (eight with the state groups on), so the daemon runs with 12 and raises a lower `--workers` to 12 when state is on; with fewer workers than subscriptions every one-shot call queues behind subscriptions that never end.

### What it costs the TV

Measured on 2026-10-29 on an OLED65B3PUA (webOS 10.3.2, firmware 33.31.75) with the daemon as the only server and Home Assistant publishing to a test broker: the daemon is 5–11 MB resident, no Node process runs, and a full `/api/stats` collection takes 0.2–0.3 s. The TV was under heavy load from another app (load average about 33) and had 346–503 MB of its 1713 MB available. `scripts/footprint.sh` measures CPU, memory and children over a minute.

---

---

## Platform constraints

- **32-bit ARM userspace**: the daemon is built with the webOSbrew SDK for ARM and runs on the kernel's 32-bit userspace even where the kernel is 64-bit. `runtime.json` records the glibc symbols (2.12 at most) and the libraries (libcurl, OpenSSL, libatomic) it ships beside it, and `tools/runtime_payload.py` refuses a build that needs more.
- **Strict ES5 for the TV's own browser**: the pages the TV shows run in its Chromium (38 on webOS 4); only the phone dashboard may use modern JavaScript.
- **BusyBox `run-parts` Hook Naming**: The webosbrew startup system invokes user hooks with `run-parts /var/lib/webosbrew/init.d`. BusyBox `run-parts` strictly ignores any filename containing a dot (`.`), so the boot hook must be named `50-cleantv` without `.sh`.
- **Luna Bus Introspection**: Control commands interact with webOS via native `luna-send` calls (`com.webos.audio`, `com.webos.service.tvpower`, `com.webos.applicationManager`, `com.webos.notification`, `com.webos.service.settings`, `com.webos.service.eim`).

---

---

## eMMC health vs wear

Under the **JEDEC eMMC 5.0** specification, `/sys/block/mmcblk0/device/life_time` returns byte estimates for SLC and MLC partition write cycles:
- `0x01` indicates **0% – 10% of rated device write cycles used**.
- This means **>90% of drive life remains** (Healthy).
- `pre_eol_info` returning `01` indicates normal endurance (<80% reserved blocks consumed).

To prevent user confusion, the daemon translates this into both a human-friendly health state (`>90% (Healthy)`) and a wear estimate (`0-10% used · Normal EOL`).

---

---

## Where the telemetry comes from

webOS 4.x has **no generic Linux thermal interface**. `/sys/class/thermal` exists
but is empty, and there is no `hwmon` at all, so any guide pointing at
`thermal_zone*/temp` returns nothing on this hardware. LG exposes its own tree
instead:

| Path | Meaning |
| :--- | :--- |
| `/proc/lg/pm/temperature` | SoC temperature, **plain °C** (not millidegrees) |
| `/proc/lg/pm/current_load` | CPU load, % |
| `/proc/lg/pm/frequency` | kHz |
| `/proc/lg/pm/status` | per-core load, governor, AVS currents |
| `/sys/block/mmcblk0/device/life_time` | eMMC wear (`0x01` = 0–10% used) |
| `/sys/block/mmcblk0/device/pre_eol_info` | `01` Normal / `02` Warning / `03` Urgent |
| `/mnt/lg/cmn_data/mrcu/mrcu1.info` | Magic Remote model, BDAddr, and firmware, as at pairing. Its `Battery = 52(M) 35(L)` is the remote's battery thresholds, not its charge, so the level comes from the remote (see [Reading the Magic Remote's battery](#reading-the-magic-remotes-battery)) |
| `/proc/lg/hdmi20/port[0-3]/status` | Real-time HDMI receiver PHY mode (FRL 48 Gbps vs TMDS), chroma (RGB 4:4:4), HDCP, cable error counter, ALLM, VRR |
| `/proc/lg/pe/hdr_status` | Picture engine live video format, colorimetry standard (`BT.709`, `BT.2020`), and peak nit levels |
| `/var/luna/preferences/environmentCondition` | Hardware configuration (SoC generation `_O22_`, DDR RAM, refresh rate, eye sensor) |

**Do not read `/proc/lg/pm/ts_enable`** — it segfaults the reading process.

The receiver's PHY mode, chroma, and HDCP version are named in
`native-tv/src/domain/names.cpp`, which gives both the display string in `hdmi_diag` and
the Prometheus label from the one raw value. The module holds the server's
other tables of raw values and their names as well: the power states and
whether each has the system and the screen on, the inputs, the picture modes,
the sound outputs, logo dimming, the energy saving steps, the Pixel Refresher
and compensation status, and the eMMC pre-end-of-life state. The dashboards'
scripts run in the browser and keep their own display names.

The `port<n>` receivers are not numbered as the inputs are, and each keeps its
link whichever input is on screen. configd holds the board's wiring as
`inputMap.videoInputMapIndexInfo0`, an `assignment` of `hdmi1` to `hdmi4` to a
receiver number, or `none` for an input the board does not have. An input's
signal is read from its own receiver only. Where configd has no map, the base
table is used, HDMI 1 to 4 on receivers 3, 2, 1, and 0, as every board measured
is wired: a C4 and a CX by their table, a B8 with HDMI 2 on receiver 2, and a
C9, which has no map, with HDMI 2 on receiver 2 and HDMI 4 on receiver 0.

The format and HDR metadata of the source on screen come from
`com.webos.service.videooutput/getStatus`, in the `videoInfo` of the connected
sink: `hdrType`, the colorimetry, `pixelEncoding`, and for HDR10 the CTA-861
static metadata in `HDMIHDRInfo`. Its mastering maximum, MaxCLL, and MaxFALL are in cd/m², and its
mastering minimum in units of 0.0001 cd/m²; a MaxCLL or MaxFALL of 0 means the
source gave none.
`hdrType` snake-cases to `dolby_ll`, named `dolby_vision_low_latency`, when the
source does the Dolby Vision mapping (player-led) and sends a BT.2020 signal,
and to `dolby_vision` when the TV maps it from a BT.709 RGB 4:4:4 carrier. The
picture settings' `dynamicRange` is `dolbyHdr` in both. Its `ALLM` suffix, like
`isAllm` in the receiver's status file, is the source asking for low-latency
processing in any format, and is independent of either.
The dashboard's badge beside the resolution shows the HDR type, with "Low
latency" after it on that suffix, and falls back to the picture settings'
dynamic range while the TV reports no format, as in standby.
The names of the dynamic range, the HDR type, the EOTF, the colorimetry, and
the pixel encoding come from `native-tv/src/domain/names.cpp`.

The audio output in the stats is named from the `soundOutput` of
`com.webos.service.audio/master/getVolume`, which uses the sound settings'
keys, or `tv_speaker_bt_surround` for `tv_speaker_bluetooth` when the
Bluetooth mode is `surroundMode`. Only a TV without that service is named
from the `scenario` of `com.webos.audio/getSoundOut`: the scenario is
`tv_speaker_ext` on TV Speaker + Optical, and getSoundOut fails outright on
TV Speaker + Bluetooth with nothing paired.

Whether the volume can be set, only stepped, or not changed at all where the
sound goes comes from the same service's `adjustVolume`,
`externalDeviceControl` and `volumeSyncable`. Those are not always right: an
OLED65G5WUA (webOS 10) on optical showed a level of 10 that no change moved.
So when the TV refuses a volume or mute change with "Current Scenario doesn't
support", the volume counts as not changeable until the sound goes elsewhere.

A mute on a Bluetooth output (`bt_soundbar`, `tv_speaker_bluetooth`,
`tv_speaker_bt_surround`, by the same service's `soundOutput`) is sent as the
remote's mute key, 113 through `com.webos.service.networkinput/test/sendKeyCode`,
because `com.webos.audio/setMuted` leaves the speaker playing. The key toggles,
so it is pressed only when the service's `muteStatus` differs from the state
asked for. Other outputs, a refused key, or no `muteStatus` keep `setMuted`.

The TV's DNS name in the stats, `hostname`, is a reverse lookup of its IPv4
address on the home network, `address`. It is looked up in the background and
never on a request: the stats carry the cached answer, and the first after a
start or an address change has none. A name, no name, an error, and no answer
within 3 seconds are all cached for an hour, so a network without a reverse
zone is not asked on every scrape. `dns.reverse` has no timeout of its own, so
a later answer is dropped.

webOS 3.9 has no temperature source at all: `/proc/lg/pm/temperature` is absent,
nothing under `/proc/lg` or `/sys` is named for temperature, `/sys/class/thermal` is
empty, there is no `hwmon`, and `systemproperty` rejects every temperature key. The
server reports this as `capabilities.thermal: false` so the dashboard can distinguish
it from the ~80s post-boot window where the file exists but reads 0.

### CPU use: /proc/stat per core, not LG's load line

LG hot-plugs CPU cores (`/proc/lg/pm/mp_enable`), so the aggregate `cpu` line in
`/proc/stat` can go *backwards* between samples: the idle figure has been seen
dropping from 324186 to 228324 across two reads seconds apart. The per-core
lines are used instead, comparing only cores present in both samples whose
counters both advanced.

The `load:` line in `/proc/lg/pm/status` and `current_load` are instant readings
against the cores and clock that are up. On a C2 the line read 34% beside 6%
measured over the same seconds, and Home Assistant, sampling it once a minute
in standby, showed 6-64% for a TV doing little. So `load` is the busy share of
the whole processor since the previous reading (at least 5 s), with offline
cores counted as idle; `cores` is each online core's own share. LG's figures
are used only where `/proc/stat` gives nothing.

### The first read after start

The first `collectStats` after the server starts asks every luna service afresh,
one after another, each a `luna-send` start spaced by `child_process`: 4.7-4.8 s
on a C2 (webOS 9.2). The dashboard's groups
stay hidden until it returns, so its first request is `/api/stats?fast=1`.
`earlyStats` answers that from what `collectStats` has before its first luna
call (device, load, memory, network, uptime, temperatures), marked
`"loading": true`, and starts the full read if none is running. Once a full read
has completed, `?fast=1` is the same as without it. Only the dashboard in a
browser asks; the TV pages and Home Assistant wait for the full read.

## OLED panel counters, and their units

The panel timers do not share a unit, which is the single easiest thing to get
wrong here. Furthermore, webOS 9 and later (e.g. a C2 updated to 9.2) moved several counters
to a dedicated service and changed filesystem file paths:

| Value | Older webOS (B8, 4.x–8.x) | Modern webOS (C2, 9.x / 22+) | Unit |
| :--- | :--- | :--- | :--- |
| **Panel usage time** | `com.webos.service.tv.systemproperty/getSystemProperties` (`panelUsageTime`) | `com.webos.service.panelcontroller/getPanelUsageTime` (`panelUsageTime`) | 10-minute units — divide by 6 for hours |
| **Last compensation** | `lastCompensationTimestamp` (Luna) | `/mnt/lg/cmn_data/pnwash/autoOffRsLastTime` | 10-minute units (Luna) / whole hours (fs) |
| **Off-RS hours (fs)** | `/mnt/lg/cmn_data/pnwash/autoOffRsTime` | `/mnt/lg/cmn_data/pnwash/autoOffRsLastTime` | whole panel **hours** |
| **Refresher hours (fs)**| `/mnt/lg/cmn_data/pnwash/autoPnwashTime` | `/mnt/lg/cmn_data/pnwash/autoJbLastTime` | whole panel **hours** |
| **Off-RS interval** | `/mnt/lg/cmn_data/pnwash/autoOffRsIntervalHomeMode` (`24`) | `/mnt/lg/cmn_data/pnwash/autoOffRsInterval` (`4`) | 10-min units (older) / whole hours (newer) |
| **Refresher cadence** | Constant (2,000h) | `/mnt/lg/cmn_data/pnwash/autoJbInterval` (`2000 ok`) | whole panel **hours** |
| **Off-RS completed cycles** | &mdash; | `/mnt/lg/cmn_data/pnwash/completedOffRsCount` | integer count |
| **JB refresher cycles** | &mdash; | `/mnt/lg/cmn_data/pnwash/completedJbCount` | integer count |
| **Compensation failures** | &mdash; | `/mnt/lg/cmn_data/pnwash/failAlertCount` | integer count |
| **GSR stress events** | &mdash; | `com.webos.service.oledepl/getGlobalStressReduction` (`stressCount`) | integer count |
| **Panel silicon info** | &mdash; | `com.webos.service.panelcontroller/getOledCellInfo` / `getOledTconInfo` | Cell ID & TCON FPGA FW |

On older TVs, the interval file reading `24` means four hours, matching LG's documented
cumulative-viewing cycle — not twenty-four. It is expressed in the same 10-minute units as
the Luna counters it gets compared against, while `autoOffRsTime` alongside it is in
hours. Confirmed on a live TV: `autoOffRsTime` 3426 against a `panelUsageTime`
of 20576 (÷6 = 3429).

On webOS 9+ TVs, `autoOffRsInterval` is expressed directly in whole hours (`4`),
`autoJbInterval` reports `2000 ok`, and `panelcontroller/getPanelUsageTime` provides
the live usage counter in 10-minute units. Confirmed on an LG C2: `autoOffRsLastTime` 4767
against a `panelUsageTime` of 28614 (÷6 = 4769).

## Panel detection

Panel-lifecycle features are gated on panel type, detected once via
`/var/luna/preferences/paneltype_oled`, the model name (`OLED...`, or one of the OLED lines
whose model numbers lack the prefix: Flex and Objet Posé `LX`, Easel `ART9x`), or pnwash
filesystem records. The pnwash check also runs when the model name is known, so an unlisted
OLED without the prefix is still found. `panelUsageTime` is not a signal: LCD TVs report it too. On an LCD/QNED TV they are
omitted from the dashboard and withheld from MQTT discovery, with retained discovery configs
cleared so they do not linger in Home Assistant as orphans. Reporting `0 hours` would read as a real
measurement.

## Deploying over ssh

Two things bite when moving off telnet, both because an inline `ssh` command
becomes the remote shell's own `argv`:

- **`pkill -f cleantv-daemon` kills the shell running it.** Its command line contains
  that path, so it matches itself. The bracket trick does not save you either,
  since the path appears again in the start command. Hence `cleantvctl`: inside a
  script file the shell's argv is just the script.
- **`setsid ... &` does not detach.** The child inherits the ssh session's stdin
  and dies when the connection closes — the server starts, publishes discovery,
  then vanishes. `start-stop-daemon -b -m` survives.

Where the TV has `systemd-run`, `cleantvctl start` and `restart` run again under
`systemd-run --scope`, so the server and its watchdog are in a scope of their own.
Otherwise they are in the cgroup of whatever started them, and an LG service's
restart kills its whole cgroup: upstream Glasshouse found the Homebrew Channel's
start-up, and with it the server, its SSH and telnet, running in
`webapp-mgr.service` on a 50NANO756PR (webOS 6), which some settings changes
restarted, and in `ls-hubd.service` on a C2 (webOS 9.2.2). A scope is made first
with `/bin/true`, so where none can be made the action runs where it is, once.
It is skipped off a TV (no `/usr/palm/applications`), when already in a `cleantv`
scope (the daemon restarting itself through `cleantvctl restart`), and for every
other action. The Homebrew Channel's own SSH and telnet stay where they are.

`rsync` ships with the Homebrew Channel but is broken on-device: it cannot load
`libcrypto.so.1.1`. Use `scp`, which works over the sftp subsystem.

## Server release deployment

The dashboard no longer checks for or installs Native Tv server releases. Deploy a release from a checkout with `native-tv/lifecycle/deploy.sh`, or install the Homebrew Channel package. A TV that still has an updater from an older release can use it to install the first release without that feature. Current releases do not ship a Native Tv self-updater. See [Updating](../getting-started/managing.md#updating).

## Fonts

Roboto, cut to Latin as WOFF (Regular and Medium, about 17 KB each), under the
Apache License 2.0. Both the browser dashboard and the TV pages use it, so the
two surfaces are the same product. It is served by the TV, so the pages need
no internet access; the licence text ships alongside it in
`native-tv/assets/fonts/`.

## App icons

Apps carry their own icons, in whatever shape and padding their vendors chose.
`readAppIcon` (`src/service/app_icons.cpp`) first looks the app up in
`assets/app-icons/app-icons.pack`, by its id and then by its title (lower-case
letters and digits, `+` as `plus`), and serves the app's own icon only when the
pack has neither. Every route that serves an icon goes through it: the
dashboard, Native Tv Home and the shared `/icons/<appId>.png` addresses.

The pack is built by `native-tv/tools/gen_app_icons.py` from
`native-tv/design/app-icons.json`. Every icon sits on one dark rounded-square
tile with the same size and padding, so the apps read as a set on the TV's dark
UI. A brand's logo is drawn as its owner publishes it, in its own colours, and
is never recoloured: Dashboard Icons (Apache-2.0, pinned commit) supplies it,
and where the plain logo is dark (X, Apple TV, Prime Video, TikTok, Peacock,
Tidal, SoundCloud) the file names the brand's own variant for dark surfaces
(`name` in `brands`). LG's apps, whose glyphs come from `assets/icons/material/`,
get the glyph in the kit's accent colour on the same tile. The tiles have
square corners: the dashboard rounds them to 8 px at 38 px, and Native Tv Home
to 10 px at 44 px.

A logo drawn on a tile of its own takes a `mask` (`light` keeps its white marks,
the brand's reversed logo), and a wordmark a larger `fill`, so it stays readable
at 44 px. To cover another app, add its id or normalised title to `logos` (and
its brand to `brands`, if new) or `glyphs`, run
`uv run native-tv/tools/gen_app_icons.py` and commit the pack. Title keys catch
store apps whose ids differ between regions; an id key is exact. The pack is
about 340 KB and installs with the other assets (`deploy.sh` lists it).

The themed icons are for the dashboard, Home Assistant and Home's round row. The
Apps tab on the TV shows each app's own art instead (`/api/home/icon?id=...&own=1`
skips the pack): a flat tile in the colour the app declares, the art large in the
middle, so a brand's art is never redrawn.

No set covers every app: Dashboard Icons lacks LG's apps and most regional
broadcasters. LG's apps therefore get Material glyphs, and anything unmatched
keeps its own icon, whatever its look, so that no brand is redrawn.

## Admin PIN

`service/admin_pin.{hpp,cpp}` keeps the PIN: four digits stretched with
PBKDF2-HMAC-SHA256 (20,000 rounds, about 0.1 s on the TV) over a random salt,
in `admin-pin.json` beside the other state, with a flag for the default 0000.
Unlocking checks the digits and opens a session, 128 random bits kept in
memory for ten idle minutes (sixteen at most, so a restart or a new PIN ends
them all). Five wrong PINs in a row start a lock-out of 30 seconds that doubles
to an hour; it is one counter for the whole TV, so guessing from several
machines gains nothing, at the price that a machine on the network can keep
the check locked for the owner. A client sends the session as
`X-Admin-Session`.

The front door checks it once, after the token gate: `adminRoute()` lists the
`POST` routes that need a session (app install and uninstall, `/api/ssh`,
`/api/services/toggle`, `/api/backup`, `/api/settings`, `/api/admin/pin`) and
`adminControlAction()` the `/api/control` actions (`reboot`, `powerOff`,
`setDashboardPort`, `setNetworkDebuggerAllowed`, `installRelease`, `tvAppInstall`,
`tvAppRemove`). Both apply to the TV's own loopback requests, which the token
gate trusts, so the TV app asks too. The gate trusts loopback only with a
loopback Host (`localhost`, `127.0.0.1`, `[::1]`; `loopbackRequest()` in
`http_auth`), so a DNS-rebinding page in the TV's browser is not the TV. Those
answer 403 `{"pin":true}` until the request carries an open session; with no PIN
set the check passes, so an install with none behaves as before. To guard
another route, add it to those lists and to the manifest note in
`contract/routes.json`. MQTT commands do not pass through it.

The dashboard keeps the session in `sessionStorage`. `ui/core.js` wraps `fetch`
to send it on API requests and, on a 403 with `pin:true`, to raise the prompt
(`askPin()` in `ui/server.js`) and retry the request once. A 401 raises the
same prompt as the passcode screen: `POST /api/admin/login` checks the PIN under
the same lock-out and answers the configured token, which the page stores as a
link would. It is refused while the PIN is the default, since anyone on the
network could try 0000 and would get the token. Onboarding sets the PIN on the
TV-only setup route (`action: "adminPin"`), and the first PIN from the network
needs the token, so a machine on a token-less install cannot set it first.

## TV pages and their design system

The pages follow Google's TV Design Kit; `shared/common.css` holds the tokens
and component states.

Each TV page owns its markup, styles and behaviour under
`native-tv/assets/google-tv/pages/`:

```text
google-tv/
  shared/
    common.css
    common.js
    qr.js
  pages/
    setup/
      index.html
      setup.css
      setup.js
    setup-phone/
      index.html
      setup-phone.css
      setup-phone.js
```

`shared/common.css` is the single source for reusable TV styles: fonts, reset,
type, themes and components from Google's TV Design Kit. Its named
`/* @section name */` blocks are selected by each HTML file's `data-sections`
attribute, in the order listed. Setup selects `tokens fonts reset base button list`
and the phone form selects `reset`. The server
includes only those blocks, so sharing a file does not make a page parse the
entire stylesheet.

Chromium 38 (webOS 3.x) has no CSS custom properties, so the token table is
documentation and rules use literal values. Sizes are in rem, 1rem being 1%
of screen height: the base section sets it to 1vh, and the fixed 1920x1080
Home stage sets 10.8px. `.focus` is focused, `.on` selected and `.dim`
disabled.

A page names its parts with `<link>` and `<script src>` under
`/assets/google-tv/`, and the daemon (`http_static_assets.cpp`) puts them back inline on its first
request, so the TV gets one response with nothing to fetch before the first
paint. Font URLs in those parts gain `?v=<build>` and are cached for good.
The TV pages are not compressed: they load over loopback, and compressing at
start-up risks the stall `loadUI` describes. An HTML stylesheet ID is preserved
when inlined: Home's `id="look"` remains an editable style element for colour
customisation. `shared/common.js` owns English text interpolation and HTML
escaping; `shared/qr.js` owns QR rendering. Shared scripts precede page scripts
and are joined with explicit statement boundaries.

`/assets/setup.html` redirects to the setup page. The flat setup and phone setup
addresses under `/assets/google-tv/pages/` resolve directly to the assembled pages.
The Homebrew launcher opens `io.github.leonardpitzu.cleantv.dashboard` through the webOS app manager.

Keep static CSS and JS out of these HTML files. Page-specific styles belong
beside the markup; reusable rules belong in `shared/common.css`. Runtime values
such as transforms, progress widths and app colours are still set by JavaScript
because the oldest supported TV engines lack CSS variables. Add new assets to
`deploy.sh`'s `FILES`; the package builder reads that same list. The main phone
dashboard under `native-tv/web/ui/` and the packaged launchers keep their
existing structure. Deployment stages the phone sources into the legacy server
asset layout while HTTP hosting migrates. The one-time setup-phone form belongs
to the setup flow and is also assembled into one response, with no font or
script requests on its temporary listener.

---

## Consent flags are rebuilt from LG's agreement documents at boot

`/var/luna/preferences/eula` is a mirror. `com.webos.settingsservice` holds the
values under the `eulaStatus` key and regenerates the file, and its `eula.md5`
sidecar, at boot - so editing the file directly reverts. Flipping
`thirdPartySharingAllowed` in the file survived inspection, the dashboard and 75
seconds of runtime, then came back byte-identical after a reboot (md5
`85aca988...`, mtime set during boot).

Writing through the service works, but the flag alone does not survive a boot.

`eulaStatus` is derived from a second record: `eulaInfoNetwork`, LG's agreement
documents with an accepted flag on each. At boot the firmware rebuilds every
mapped flag from the accepted documents, so a flag written on its own is
overwritten by whatever its agreement still says. Seen on a C8 (webOS 4.4.0).

**Both firmwares rebuild.** An earlier note here said a B8 on 4.4.3 did not, on
the strength of `cookiesAllowed` surviving a reboot. That flag is absent from
`eulaMappingList`, so the rebuild never touches it - the one flag that was
exempt, generalised to all of them. Measured properly on the same B8:

| Write | After a reboot |
| :--- | :--- |
| `thirdPartySharingAllowed` false, document left accepted | back to `true` |
| the same flag through the panel, withdrawing `S_ADG` | still `false` |

So a write has to move both records. Switching a flag on accepts the documents
it needs; switching it off withdraws those no remaining flag requires, and any
flag resting on one goes off with it. A document needed by a flag that cannot
be switched off is never withdrawn, which is what keeps Terms of Use in place.

Several flags share one document, so they can only be switched off together.
The panel names them before they are clicked.

`eulaInfoNetwork` also carries the document titles - `S_ADG` is the "Viewing
Information Agreement" - and is the only place on the TV that names them. The
file that caches it does not exist on webOS 9, so it is read from the service.

Two quirks. `getSystemSettings` answers for `eulaStatus` only when no `category`
is given - `general`, `option` and the rest return "There is no matched result
from DB". And the setter takes the whole `eulaStatus` object, so changing one
flag is a read-modify-write.

A flag that sticks still only records what the TV stored. It does not prove LG
honours it, and the value may be mirrored against the account server-side.

`returnValue: true` is the service accepting the call, not evidence it stored
anything - writing the file directly looks exactly as successful. Every write
from the panel is read back before it reports success, so a TV where the
setter is a no-op says so rather than showing a toggle that has not moved.

Which flags exist varies: a B8 on 4.4.3 has 21, a C2 on 9.2.2 has 23, including
`marketingOnAllowed`, `shoppingOnAllowed` and `takeOnAllowed`, and no
`allAllowed`. `eulaMappingList` differs too - `additional1Allowed` is in a group
on 4.4.3 and in none on 4.4.0. Nothing about the TV is hardcoded for that
reason: the mapping decides which flags the panel will write, and a TV that
publishes no mapping gets no toggles on undescribed flags at all.

## luna-send prints nothing without a tty

Over a non-interactive ssh command it returns an empty string and exit 0, which
reads as a call that succeeded silently. What matters is its standard input: at
end of file before the reply comes (`ssh -n`, `echo |`) it prints nothing, and
held open it answers (a G3, webOS 9.2.2). Use `ssh -tt`, or
`sleep 5 | luna-send ...`. Calls made by the daemon
on the TV itself are unaffected - this bites when testing by hand, and it is an
easy way to convince yourself a change worked when nothing ran.

## Shortcut button mapping is owned by LG's servers

Researched and built, then dropped before shipping: it cannot be made to work
from a cold boot. Kept here because the constraints are expensive to rediscover
and none of them are visible from the outside.

**Why it was dropped.** Every route needs the compositor to read a changed key
filter, and the only hook available runs too late. `startup.sh` invokes
`run-parts /var/lib/webosbrew/init.d` from the Homebrew Channel service, well
after `surface-manager` has started and read the stock file - measured on a C2,
the compositor was serving windows at 15s uptime and the hook ran at 35s. A
bind-mount applied then does nothing until the compositor restarts, and
restarting it mid-boot tears down the UI and fires a burst of system
notifications. So the choice is a disruptive restart on every boot, or buttons
that stay stock until something else restarts the compositor. Neither is worth
having.

The remote's streaming buttons (Netflix, Prime Video, Disney+ …) resolve through
`mapping_info` in the settings service, `category: "other"`, which
`/usr/lib/qml/KeyFilters/appLaunch.js` reads at compositor start. Writing it
works and persists, so it looks like the place to remap a button - but
`cb_getHotkeyInfo()` treats LG's cloud response as authoritative: it overwrites
the in-memory table and then writes that back over the settings key. Measured on
a C2 (webOS 9), a `rakutentv` remap read back correctly and then returned to the
stock `ui30` after a compositor restart, the payload shrinking 8319 to 7248
bytes as LG pushed its own list.

Two further details from that file:

* The subscription at `appLaunch.js:615` is registered *without*
  `"subscribe": true`, so even an unclobbered value is read only at compositor
  start. Any mapping change needs a `surface-manager` restart regardless.
* `isActive` on each entry marks the buttons the model and its remote actually
  have, which is the per-model list to offer and needs no hardcoded table. The
  button-to-key-constant pairs come out of `getPowerOnReason()` in the same
  file, so both follow the firmware rather than this repository.

The remap therefore catches the key earlier: `systemUi.js` runs before
`appLaunch.js`, so a `case WebOS.Key_webOS_<Name>:` added to
`handleSystemKeys()` that returns `KeyPolicy.Accepted` launches the chosen app
and the CP-hotkey handler never sees the press. The prototype bind-mounted a
patched copy, rebuilt each time from a pristine original so cases cannot
compound, and refused to mount anything `node --check` rejected - a key filter
that does not parse takes the compositor down with it. The mount does not
survive a reboot, so a power cycle is always the way back; the boot hook
re-applied it, before the compositor starts where it can, which saves a restart.

Two traps when working on it: validate the staged copy under a name ending
`.js`, since `node --check` refuses an unknown extension like `.tmp` and the
check then fails every time; and `/var/log/messages` timestamps are UTC while
`date` is local, which makes a fresh button press look an hour stale.

### webOS 4 differs in five ways, all of them load-bearing

Verified on an OLED65B8SLC. The feature works there, but nothing about it can be
assumed from the webOS 9 shape:

| | webOS 9 (C2) | webOS 4 (B8) |
| :--- | :--- | :--- |
| Key filters | `/usr/lib/qml/KeyFilters` | `/usr/lib/qt5/qml/KeyFilters` |
| Button named by | `powerOnReason = "netflix"` | `appId = "netflix"` |
| Button list | `mapping_info`, filtered on `isActive` | absent — settings returns "no matched result from DB" |
| Init | systemd, `systemctl restart --no-block` | upstart, `initctl restart` |
| `node --check` | present | absent (node 0.12) |

The missing `mapping_info` means there is no way to know which buttons the
remote physically has, so the list falls back to every button the firmware can
launch — three on the B8, one of them `ivi`, which a UK remote does not carry.
Assigning a button that is not there simply never fires, so the fallback is
offered with that said plainly rather than withheld.

Without `--check`, the staged file is validated by compiling it instead:
`new Function(src)` raises on a syntax error and never runs the body, which
matters because the body expects QML globals that do not exist in node.

The insertion point is the top of the `switch (key)` in `handleSystemKeys`,
not above a named case. On webOS 4 several stock cases are a fall-through group
— `Qt.Key_Super_L` and `Qt.Key_Menu` fall into `WebOS.Key_webOS_Recent` — and a
case placed inside one would capture the Home and Menu keys with it. The top of
the switch belongs to no group, and a case ending in `return` cannot be fallen
into.

## tvpower reboot does not reboot

`luna://com.webos.service.tvpower/power/reboot` accepts the request, validates
its parameters (omitting `reason` returns `errorCode -7`) and reports success -
but the kernel never restarts. Measured on an OLED65B8SLC running webOS 4.4.3:

| | uptime |
| :--- | :--- |
| before the call | 12810s |
| after (set was off the network ~65s) | 12871s |

It behaves like a standby transition. `/sbin/reboot` performs a real restart:
uptime reset to 60s, with services and the webosbrew boot hook all returning
cleanly. The reboot control therefore uses the kernel path, replying to the
client first because the process is about to go down with the system.

## Why the TV powered on

`com.webos.service.tvpower/power/getPowerOnReason` answers why the TV last
powered on, such as `remoteKey`, `wakeOnWiFi`, `alwaysOn`, or
`rebootByOnRegular`, and `power/getPowerOnTime` answers `uptime`, since boot,
and `ontime`, since the TV last powered on and 0 in standby, as strings of
seconds. Native Tv reads both at start, logs
`power: on by rebootByOnRegular, up 12 s`, and reads them again after each power
transition, never for a request. `/api/stats` gives them under `powerState` as
`onReason` and `onTime`, null on a TV without the methods, with the times moved
on by the time since the read. Transitions come from the power-state
subscription, which runs whether or not MQTT is on; the MQTT bridge shares it.

Each change of the raw power state is logged, as in
`power: Active -> Active Standby`. A transition to on waits for the reason read
after it and ends `on by remoteKey`; any other is logged before the read.
tvpower has no method for the reason for a power-off, and its line for it is in
`/var/log/messages`, on tmpfs, so after each line the [syslog
forwarder](#forwarding-the-logs-to-syslog) polls at once rather than at its next
5-second tick, which a C4 (webOS 9.2) powering off beat. The kernel log keeps
its 30-second schedule.

## The thermal sensor lags boot

`/proc/lg/pm/temperature` reads a literal `0` for roughly the first 80 seconds
after a restart - valid at 83s uptime on the test set, still `0` at 73s. That
is not a measurement, so it is reported as `null`, kept out of the history ring
buffer, and shown as a dash. Publishing it would put a false 0&deg;C spike into
Home Assistant's history on every reboot.

## Remote control keys and the Home launcher across webOS versions

The D-pad and navigation keys (`up: 103`, `down: 108`, `left: 105`, `right: 106`, `ok: 28`, `back: 412`) operate uniformly through `luna://com.webos.service.networkinput/test/sendKeyCode`, but the Home button has two fundamentally different architectures across webOS generations:

* **Modern webOS (webOS 6+, 2021+)**: The home screen was redesigned as a standalone full-screen application (`com.webos.app.home`). It does not respond to standard remote evdev key codes, but launches reliably via `com.webos.applicationManager/launch` with `{ id: 'com.webos.app.home' }`.
* **Legacy webOS (webOS 3–5, 2016–2020)**: `com.webos.app.home` does not exist as an installed application (returning `{ errorCode: -101, errorText: "not exist" }`). Instead, the Home launcher is an integrated system UI overlay ribbon (`superRibbon` inside Qt `surface-manager`).

### Why sendSpecialKey fails silently on webOS 3–5

Calling `com.webos.service.networkinput/sendSpecialKey` with `{"key": "HOME"}` returns `{ returnValue: true }`, but fails to bring up the Home launcher on screen.

In Qt's `KeyFilters/systemUi.js`, `Qt.Key_Super_L` (Linux keycode 125, `KEY_LEFTMETA`) implements a long-press discriminator:

```javascript
if (key === Qt.Key_Super_L) {
    if (pressed) {
        if (autoRepeat) return KeyPolicy.Accepted;
        global.prepareToGoHome();
        if (!longPressTimer.isRunning(key))
            longPressTimer.set(key, 1000, global.gotoRecents);
    } else {
        if (longPressTimer.isRunning(key)) {
            global.goHome();
            longPressTimer.cancel();
        }
    }
}
```

On key release, `global.goHome()` is called **only if** `longPressTimer.isRunning(key)` is true. `network-input-service`'s internal `UInputWriter::sendKeyPress` sends key press and key release back-to-back with 0ms delay. When both evdev events arrive in the same event tick, Qt processes them before the timer is active, so `goHome()` is never triggered.

### The dual-strategy solution

The server attempts to launch `com.webos.app.home` first. If that succeeds (webOS 6+), it returns immediately. If the launch returns `returnValue: false`, it falls back to direct event injection using `injectKey(125, cb, 100)`.

The 100ms hold duration between key-down and key-up gives Qt's event loop sufficient time to arm `longPressTimer`, ensuring `global.goHome()` fires on release (`LSM NL_HOME_SHOWN`) and toggles the native Home launcher ribbon on webOS 3–5.

### Key presses go ahead of telemetry

Remote keys forwarded over MQTT, the arrows, OK, Back and Home, jump the queue
of luna-send calls. Telemetry makes about a dozen calls per collection, and a
key press arriving during one used to wait behind them. A key now goes ahead of
every call waiting, may run beside the usual two, and keeps the gap between
child starts. Keys run one at a time, since two `sendKeyCode` calls running
together can finish out of order. A key schedules no telemetry read of its own;
an app it opens reaches Home Assistant through the foreground-app subscription.
Each key's wait and run time is logged at debug level.

## Remote keys through the compositor's filter chain

The compositor, `surface-manager`, does not act on remote keys itself. It reads
the configd key `com.webos.surfacemanager.keyFilters`, an ordered list of
`{ file, handler }` pairs, loads each file into a JavaScript shell that holds
the compositor's objects by name (`applicationManager`, `settingsService`,
`volume`, the views) and calls the handlers in order for every key with
`(key, pressed, autoRepeat)`. A handler returns `KeyPolicy.NextPolicy` to let
the next one see the key, `Accepted` to consume it, or `NotAccepted` to pass it
to the app in front. LG's handlers are in `/usr/lib/qt5/qml/KeyFilters/`: a CX
(webOS 5.6) has 14 entries across `systemUi.js` and `appLaunch.js`, a C5
(webOS 10.3) 21 across four files. The Netflix and Prime Video buttons, Guide,
Input, TV, the color keys and Home are all cases in those files, each ending
in `applicationManager.launch` or a view call.

The compositor subscribes to the key. On a change it destroys every loaded
filter, reloads the files from disk and builds the chain again
(`StarfishKeyFilter.qml`, `onKeyFiltersChanged`), so a new list takes effect at
once with nothing restarted. configd keeps a set value across reboots, as it
does for the preload list.

The daemon's remote keys module (`remote_keys_reconciler`) uses that, but writes the chain as little as it can, because
a reload is not free: it runs every LG filter's `init()` again, and with the
TV in Game mode that opens the Game Dashboard (`com.webos.app.quicksettings`,
logged as `NL_GAMEDASHBOARD_ENTERED` with `"entered_by":"HotKey"`) on every
write. So the filter, `remotekeys-filter.js` in `/var/lib/cleantv/`, is the same
file whatever is mapped, and it is put first in the chain once, when the first
key is set. The mappings go in a configd value of Native Tv's own,
`nativetv.remoteKeys` (`{ "keys": { "blue": "com.webos.app.hdmi2" } }`, an
empty string for nothing), which the filter subscribes to in `init()` with
`lunaCall.subscribe`, as LG's filters do; a change reaches it within a second,
with no reload. configd keeps the value across reboots, so the mappings work
before the server has started. The Apps tab's copy is kept in
`/var/lib/cleantv/remotekeys.json`.

A key it names is consumed on press and release, the press opening what was
chosen with `applicationManager.launch(id, "{}")` or nothing; every other key
returns `NextPolicy`. A key set to a media control holds `media:` and the
control's name (`media:pause`) in place of an app id, and its press sends the
control's Linux key code through `com.webos.service.networkinput/test/sendKeyCode`,
the same codes as the dashboard's media buttons (OK 28, play 207, pause 119, stop 128,
rewind 168, fast forward 208, volume up 115, volume down 114, mute 113;
volume repeats while the key is held). Those keys go through the chain again, and the
filter names none of them, so they reach LG's filters and the app in front.
A key set to an action holds `action:` and its name (`action:screenOff`, `action:powerOff`) and its
press calls `com.webos.service.tvpower` `/power/turnOffScreen` or `/power/powerOff` with `{}`, the
two calls the daemon makes itself for the same actions. Screen off and Power off are offered only
while `allowControl`, and for Power off `allowPower` too, are on, since the filter runs in the
compositor where the server's switches cannot be checked; a key set earlier keeps its action if a
switch is turned off later, until it is changed. The calls are the filter's own, under its role, which
reaches `com.lge.*`, `com.palm.*` and `com.webos.*` services; a call to `tvpower` from the filter was
answered on a B3 ([research](tv-research.md#running-our-own-code-early-in-a-cold-start-b3-webos-1032)),
and the filter already calls `/power/getPowerOnReason`. That `powerOff` and `turnOffScreen` are
allowed has not been tried on a TV, and a refusal would leave the key taken and doing nothing. A key
the filter takes does not reach the daemon through the filter (its console output is in no
file, and a bus service of ours runs a fixed script that takes no input from the call), but the
daemon's reader of the remote's input devices (`remote_buttons`) does not need it: Glasshouse read a
press the filter had taken on the remote's own device all the same, for the microphone and Google
Assistant on a C2 (webOS 9.2.2, [research](tv-research.md#remote-button-codes-and-the-input-device-c2-webos-922)),
and that has not been repeated here. A key set to Home Assistant holds `action:homeAssistant` and the
filter does nothing for it, keeping the press from LG while the reader reports it as a Remote Button
event, which is why the choice is offered only for the buttons that are reported and while MQTT is
on. OK is `media:ok`, KEY_ENTER (28), for a remote whose own OK is the scroll wheel's press.
`tests/ui/test-remote-keys-filter.js` runs the
filter against stand-ins for the compositor's objects, which shows what the script does and not what
the compositor allows. Only the JavaScript filter has actions: webOS 11's native key handling only
launches apps, as it has no media controls either.
LG's files are never written. configd has no way to
delete a value, so **As LG has it** on every key leaves the filter in the
chain, passing every key on, and `cleantvctl restore-keys` takes it out, deletes
the file and leaves `nativetv.remoteKeys` as an empty map.

Only keys this TV's own filter files name are offered, found by searching them
for the symbol (`WebOS.Key_webOS_Disneyplus` is in a C5's `appLaunch.js` and
not a CX's). The compositor's enum knows more names than a given remote sends,
and a case on an unknown symbol would never match. Home and Back are not
offered, since the dashboard's own Home screen changes rely on them; volume,
mute, channel and power are handled by the microcontroller before any filter
sees them, so there is nothing to change.

The compositor reloads only on a change of the key's value: configd says
nothing to a subscriber when the same list is written again. When an update
changes the filter file, the entry is taken out and put back, two writes, the
only time the chain is written while a key is set.

A file with a syntax error costs only its own entry: the loader catches the
exception and logs it, and LG's filters still load. The filter's own console
and pmLog lines do not reach `/var/log/messages` on a CX, so what it did is
read from sam's launch lines (`NL_APP_LAUNCH_BEGIN` with the compositor as the
caller) and the app in front. On a CX (webOS 5.6) a key set to open an app
brought it to the front within two seconds of the press, a key set to nothing
launched nothing, and a key put back as LG has it left the chain as it was.

A key can also open LG's input switcher, `com.webos.app.quickinputpicker`,
offered as a choice of its own (`kind: "switcher"`) where `getAppInfo` finds
it. Launched with no parameters it shows the list the Input and ? buttons
open on a C5 (webOS 11.2.0), so every way a key opens an app opens it too.

### webOS 11: LG's own values

webOS 11 replaces the Qt compositor with a Weston one, and its key filters with
native libraries (`libappLaunch.so`, `libsystemUI.so`, `libpreProcess.so`)
named by `com.webos.surfacemanager.keyFiltersCpp`. `/usr/lib/qt5/qml/KeyFilters/`
is gone, so there is no JavaScript to put first; the old configd key is still
there, read by nothing. The remote keys module takes this path where the KeyFilters
directory names no keys and configd has `keyFiltersCpp`.

LG's launch library reads what a key does from two values at every press, so a
change applies at once with nothing reloaded:

- **Streaming buttons and Apps**: the settings service's `other.mapping_info`,
  a list of `{ name: { app_id, launch_param, isActive } }` that LG's server
  sends. A button is offered where its entry is switched on. Opening an app
  writes `{ app_id, launch_param: null, isActive: true }`; **Nothing** writes
  LG's entry with `isActive: false`, and LG then shows a toast instead of
  opening an app.
- **Guide and Home Hub**: the configd values `com.webos.keyaction.tvGuide`
  and `com.webos.keyaction.inputHub`, written as `{ action: "launch", id }`,
  or `{ action: "ignore", accept: true }` for **Nothing**. On Live TV and the
  HDMI inputs LG's filter hands Guide to the input, which opens its own guide
  whatever the value says.
- **The ? button**: LG's custom button, `other.customShortPress` and
  `other.customLongPress`, written as `{ id, type: "app", params: {} }`. A type
  LG does not know opens Accessibility, so it has no **Nothing**.

These are LG's values, not Native Tv's, so what each held before the first
change is kept in `/var/lib/cleantv/remotekeys-lg.json`, with what Native Tv last
wrote over it, and **As LG has it** writes it back. A value found different from
both is one LG has sent since, and becomes the value to put back.

LG writes its own `mapping_info` back as the TV goes into standby and twice
more as it comes back on, from the copy the microcontroller keeps for
streaming buttons pressed while the TV is off. While a streaming button or the
? button is changed, the server subscribes to `mapping_info` and sets its
values again a second after any change; more than twelve such writes in a
minute are left to the next check, so it never takes turns with LG without
end. Not every write is announced: around one switch off and on LG wrote nine
times, five of them unannounced, the last a minute after the TV came on. So
each change of power state is also followed by checks 3 s, 15 s, 1, 3 and 10
minutes after it, and the server checks at its start and every 30 minutes,
writing nothing while all is in place. The microcontroller's copy is not changed, so a streaming
button pressed to switch the TV on opens LG's app.
`cleantvctl restore-keys` writes LG's values back and deletes both files. The
other keys Native Tv offers elsewhere (Input, the color keys, Search, Info) are
not offered: their handling on webOS 11 ignores these values, as does that of
Home and **123**. Home Hub, the AI button and the ? button are offered only
there, and left out of the JavaScript filter, whose file is
unchanged.

The AI button reads no value either: `lginput2` hands it straight to LG's
voice assistant, `voiceconductor`, and holds the remote's input devices, so
nothing else can read its presses there. It logs every press, though, as
`NL_BUTTON_CLICK` with `"button_type":"KEY_VOICE"` in `/var/log/messages`. So
while the button is set, Remote keys switches `voiceconductor` off through
the background services module (`background_services`, kept by `services_keeper`), as a hidden entry that the list of background services
leaves out and its toggle refuses: its program is stubbed and the unit stopped, the boot
hook stops it at each start, and it is stopped again if found running. The
server then follows the system log itself, polling its size every 200 ms and
reading only what was added (from the start where it is smaller or another
file), rather than through a `tail` child, which the watchdog's restart would
leave running. Each press opens what was chosen, once within half a second;
**Nothing** opens nothing. With the service running its voice screen, and its
terms while they are not accepted, opened over the app; with it off, the app
opened within a second of the press and nothing of LG's did.
`remotekeys-lg.json` records that Native Tv switched the service off, so
**As LG has it** and `cleantvctl restore-keys` switch it back on.

The Alexa button goes from LG's filters to Amazon's adapter,
`amazon.alexa.adapter.plugin`, whether or not `voiceconductor` runs. The hub
starts the adapter on demand, so there is no unit to switch off; it shows
"Amazon Alexa is loading" a second after the press and opens
`amazon.alexa.view`, then Amazon's terms. While the button is set, the view is
blocked with `applicationManager/blockSystemApp` (`forceBlockSystemApp: false`,
as webOS 11 requires; a second block is answered "already blocked") and
released for **As LG has it**, and the press is answered from the log as the
AI button's is. A TV that will not block the view (a C3 on webOS 11.2.0 answers
"exist in listLaunchPoint", since the view has a launch point there) is not
asked again until the server restarts: the refusal is remembered, the block
recorded before it was asked for is taken back, and the key leaves the saved
map. The rest of a write stands, the answer carries a `note`, and the Alexa
button is not offered. The adapter's toast is not shortened by `closeToast`, so for
4 s from the press toasts are switched off with `notification/disable`, which
makes the service refuse new ones rather than queue them, and back on with
`enable`; any other toast in that time is refused too. `remotekeys-toasts-off`
in `/var/lib/cleantv` marks toasts off, and the server's start switches them back
on from it.

## Older hardware capabilities (webOS 3.x and LCD models)

Testing against 2016 hardware (such as 43UH610V-ZB and 55UH6030-UC on webOS 3.4.3) highlights several differences between older LCD platforms and modern OLED sets:

* **OLED Protections & Metrics**: 2016 UH-series models use IPS LCD panels. Features such as Pixel Refresher, Screen Shift, Logo Luminance Dimming, GSR stress counts, and panel hours do not exist on LCD hardware. The server inspects the model name at startup, sets `capabilities.oled: false`, and hides the OLED Care tab and associated MQTT discovery entities.
* **SoC Temperature**: webOS 3.x kernels (Linux 3.10) do not expose `/proc/lg/pm/temperature`, `/sys/class/thermal`, or `hwmon`. The server detects the absence of the file, marks `capabilities.thermal: false`, withholds the Home Assistant entity, and hides the Temperature section from the UI and dashboard rather than printing a fake 0&deg;C reading or empty sensor panel.
* **eMMC Flash Wear**: Older eMMC 5.0 controllers and Linux 3.10 lack the `/sys/block/mmcblk0/device/life_time` and `pre_eol_info` sysfs nodes. The server flags `capabilities.emmcWear: false` and prunes the flash wear and health cells from the Storage section.
* **Screen Off & Screen Saver**: Luna commands `com.webos.service.tvpower/power/turnOffScreen` and `turnOnScreenSaver` are designed for OLED panel protection without system standby. On LCD sets, the backlight and panel cannot be powered down independently of the main SoC, so these calls fail or are no-ops.
* **Startup Duration**: Older dual/quad-core Cortex-A9 chipsets paired with slower flash memory require significant time to complete boot initialization. The server's boot startup delay was tuned to 5s in v0.37.4, which provides sufficient margin for network interfaces and Luna routing daemons to settle without causing service crashes.

---

## The blocker's second tier takes LG's own platform with it

The blocklist is applied by bind-mounting a generated hosts file over
`/etc/hosts`, which is the only way to change it on a read-only rootfs - the
same technique webosbrew uses for `/etc/shadow` and `/etc/motd`. Verified
working: `getent hosts ad.lgsmartad.com` returns `0.0.0.0`.

Other tools edit `/etc/hosts` too: AmazOff points
`cloudfront.xp-assets.aiv-cdn.net` at its local nginx. The table carries their
lines over each time it is written. Switched off, the table comes down unless
the file underneath lacks some of them: on a C4 on webOS 10.3.1 that file is on
the read-only squashfs rootfs, so the table goes back up blocking nothing, and
stays until the next reboot. A line is never kept if it is a comment, a
localhost line, or a redirect that names a host the table decides on: the
Homebrew Channel's update block points LG's update servers at `127.0.0.1` and
`::1` and must not outlive update blocking being switched off. A sinkhole
(`0.0.0.0` or `::`) is the table's own in the table's own file, up to the
`# Kept from /etc/hosts` header, and another tool's after it; in any other file
every sinkhole is that tool's, as Life's Good Without Spying's and LG App Update
Blocker's are (they write nothing else), and is kept even where a tier blocks
the same name, so it outlives the tier being switched off. Before this, every
sinkhole was dropped, and the Homebrew Channel's update block being on, which
keeps the table mounted whatever the tiers say, stopped those tools blocking. At boot,
`50-cleantv` takes them from that boot's `/etc/hosts` before mounting and drops
the previous boot's, so a tool that is no longer started leaves nothing behind.

Block TV software updates sinkholes `snu`, `nsu`, `snu-dev`, `su`, `su-dev` and
`su-ssl` under `lge.com`. `nsu` and `snu-dev` come from
[a guide for a webOS 10.2.1 TV](https://forum.level1techs.com/t/lg-tv-block-mini-how-to/255178),
not from a capture. `tv.wiselg.com` is left out because on webOS 11 it is the
Content Store's platform, and `elastic.lgwebostv.com` because nothing found says
it serves updates.
The table is written in place rather than replaced, since app jails such as
Amazon's bind-mount it as their own `tmp/hosts` while it is mounted.

There is no switch for LG's device scans. 0.124.0 and earlier had **Answer
device scans on the TV**, which put the table up on its own and added a line
naming each host address of the TV's private IPv4 networks as itself
(`192.168.2.7<TAB>192.168.2.7`), but the scans never read the table
([LG's device scans](tv-research.md#lgs-device-scans-webos-922-c2)). The
daemon deletes its file, `/var/lib/cleantv/local_lookups`, at start. If the
table is still mounted from before an update, it is rebuilt without those
lines, or taken down when the ad blocker and update blocking are off. A line
naming an address as itself is still not carried over as another tool's.

The ads tier includes LG's ad, tracking and diagnostics hosts and a compact
list of common third-party ad and measurement endpoints. The following are
**LG infrastructure rather than advertising**, which is why they are a separate tier:

| Domain | What it actually serves |
| :--- | :--- |
| `ngfts.lge.com`, `aic-ngfts.lge.com`, `eic-ngfts.lge.com` | Content and firmware delivery CDN; the European host also serves Home search posters |
| `cdplauncher.lgtvcommon.com`, `lgchhomeapp.lgtvcommon.com` | The Home launcher's recommendations and usage reports; needed by the Content Store after a factory reset |
| Home's `homeprv`, `nudge`, `rdl`, `recommend`, `service` and `wiseconfig` under `lgtvcommon.com`, and `pnv`, `wiseresource` and `qcardservice` | Home recommendations, configuration and pairing; the bare hosts and with `aic`, `eic` and `kic`, plus the exact `ruc` names Glasshouse lists |
| `lgtviot.com`, `api`, `ocp`, `commonpush`, `push`, `sports` and `buddy` under it, and `lgeapi.com` | The ThinQ cloud, API, push, sports and LG account services: the LG ThinQ app can no longer control the TV with them blocked. Bare, with LG's regions (`aic`, `eic`, `kic`, `eu`) and the TV's country (the countries LG is seen using until it is known); OCP and ThinQ also with the region joined by a hyphen (`eic-ocp.lgtviot.com`) |
| `lgthinq.com`, `connect-client`, `common`, `iotservice`, `service`, `op-lss`, `lss`, `noti`, `prd-api` and `it-service` under it | ThinQ connection, IoT and account services; a hyphenated region (`eic-connect-client.lgthinq.com`) where LG's own names use one |
| `app.lgwebostv.com`, `lgrecommends.lgappstv.com` | The Content Store's interface and app recommendations; blocking them stops the store opening. Bare and with the TV's country only (their documented variants), with no regions |
| `eic.lgchhomeapp.lgtvcommon.com`, `app-lgwebos.pluto.tv`, `sp.pluto.tv`, `tags.tiqcdn.com`, `lg-channelplus-eu-beacons.xumo.com`, `lg-channelplus-eu-mds.xumo.com`, `bss.lgechannel.com`, `lgechannel.com` | LG Channels and its Pluto and Xumo dependencies; blocking them may affect Pluto features |
| `mtalk.google.com`, `device-provisioning.googleapis.com` | Google's [Firebase Cloud Messaging](https://firebase.google.com/docs/cloud-messaging/network-configuration) endpoints; apps that use them lose push notifications. Their use on the TV is not established; shared Google hosts such as `clients3.google.com` are left out |
| `ueiwsp.com`, `www.ueiwsp.com` | Universal Electronics' identification of devices connected over HDMI-CEC |
| `avsxappcaptiveportal.com` | Amazon's Alexa SDK asks it for `/generate_204` on a timer while Alexa runs, to tell whether the TV is online; blocked, Alexa reads the TV as offline |
| `lgtvsdp.com` (and `us.`/`gb.`/`eu.`) | Service platform behind the Content Store on webOS 4 |
| `nextlgsdp.com` (and `us.`/`gb.`/`de.`/`eu.`, the macro-regions `af`, `as`, `la`, `me`, `na`, `eu7`, and a `country7` name for the countries LG documents one for: `au`, `br`, `cn`, `hk`, `id`, `il`, `jp`, `kr`, `my`, `sg`, `tw`, `us`, `vn`, `za`; there is no `de7` or `gb7`) | The same on webOS 9 |
| `ibs.nextlgsdp.com`, `ibsstat.nextlgsdp.com` (bare, with LG's regions and the TV's country) | The `ibis_secure` and `ibis_stat_secure` services of sdx |
| `tv.wiselg.com` (bare, with LG's regions and the TV's country), `ruc.tv.wiselg.com`, `ngfts.tv.wiselg.com`, `eic-gfts.tv.wiselg.com`, `dev-ruc-ngfts.tv.wiselg.com` | LG's platform on webOS 11, where it also carries the diagnostics report upload (`rdx/10.0.0/`) and app usage statistics, so neither can be blocked on its own there. `ngfts` is the content CDN, `eic-gfts` a regional alias seen on a C4, and `dev-ruc-ngfts` a name in C5 firmware strings with no traffic seen |

`com.webos.appInstallService` names the one its own set installs from:
`http://GB.lgtvsdp.com` on a B8, `http://GB.nextlgsdp.com` on a C2. The full
tier adds whatever that file says, so a firmware using neither is still covered.

`wiselg.com` itself is on neither list, but the full tier blocks the
`tv.wiselg.com` names above, and whatever `appInstallService` names as its store.
On webOS 11 the Content Store's first request goes to `<country>.tv.wiselg.com`,
and a factory-reset TV asks for `ngfts.tv.wiselg.com` during setup
([Huttunen](https://fabricati-diem.inform.social/post/deshittification-as-a-service-part2-bypassing-the-app-store-gatekeeper/)),
which is that release's service platform, in place of the SDP hosts: on an
OLED77C5PUA (webOS 11.2.0) sdx's server list names `<country>.tv.wiselg.com`
(sign-in, set-up, logging, Home) and `<region>.tv.wiselg.com` (the Content
Store, search, app usage statistics and the diagnostics report upload, which
`getRdxServerUrl` gives as `https://AIC.tv.wiselg.com/rdx/10.0.0/`), and the
clock comes from the same servers (`systemTimeSource` `sdp`). That is Glasshouse's
measurement, not ours: none of Native Tv's tested TVs runs webOS 11. Huttunen
reports Netflix being interrupted after a cold boot with the host blocked, so
the `tv.wiselg.com` names wait for the clock, as `nextlgsdp.com` does.

The `lgtvcommon.com`, `lgtviot.com` and `ueiwsp.com` rows, and
`smartad.lge.com` on the ads tier, come from the blocklist in
[Huttunen's Deshittification as a Service](https://fabricati-diem.inform.social/post/deshittification-as-a-service/),
with his descriptions, rather than from captures of the tested TVs.

Blocking them is a defensible choice, but it means **the LG ThinQ app cannot
control the TV, and firmware updates and the app store may stop working** on
that tier. Anyone who turns it on and later
finds the Content Store broken will not connect the two events unless told, so
it is stated at the control in the UI as well as here.

### Common third-party ad and tracking hosts

The built-in host tables in `adblock.cpp` add 79 exact advertising and measurement hosts to
both tiers. It is a manually selected subset verified against
[StevenBlack/hosts at 0ced9c8a](https://github.com/StevenBlack/hosts/blob/0ced9c8a871b668a31fe194f2801d80ee046bf31/hosts)
(18 October 2026); its MIT notice is carried in the module. The set includes
Google/DoubleClick, Amazon, Microsoft/Xandr, advertising exchanges and app
analytics. Playback, authentication, shared CDN and LG platform domains are
left out of this expansion.

The TV scans the hosts file during resolution, so this is deliberately a
small selection rather than the upstream list's tens of thousands of names.
The privacy regressions cap the built-in table at 24 KiB for a TV whose country is known and, for
the Everything tier, at 32 KiB before it is (the regional names are then listed for seven countries),
check both address
families and protect representative playback and platform hosts. These are
table checks, not a guarantee that every app tolerates blocking ad requests.

The module ships through `deploy.sh` and therefore the Homebrew package too.
Existing boot reconciliation applies new release entries to a saved enabled
blocker. Custom `add` and `replace` modes still include or replace the built-in
list; Off blocks none of its hosts. No automatic upstream downloads or DNS
resolver changes are made. Hosts rules do not match wildcard subdomains,
intercept an app's private DNS resolver or separate ads from videos on a
shared host.

### Cold boot clock synchronization (`nextlgsdp.com`)

webOS sets its clock from the `X-Server-Time` header of LG's SDP servers
(`*.nextlgsdp.com`), not NTP: a C2 runs no NTP daemon and reports
`systemTimeSource` `sdp`. The Everything tier blocks those servers, so a TV that
lost its time in a power cut could not set it again, and anything using HTTPS
fails while the clock is wrong.

After a factory reset, a webOS 11 TV's clock falls back to its firmware build
date in 2024 rather than to 1970, which passes a plain year check but still
fails certificate validation
([Huttunen, Fabricati Diem](https://fabricati-diem.inform.social/post/deshittification-as-a-service/)).

To prevent this while preserving full platform blocking:
* The boot hook removes `nextlgsdp.com` from the saved table before mounting it, since
  that table is the one the previous session left, with the time servers blocked.
* When the **everything** tier is enabled, `nextlgsdp.com` is omitted from the initial
  hosts table if the clock is not yet valid.
* The server polls `com.webos.service.systemservice/time/getSystemTime` every 3 seconds.
  Once `timeValid` (or `timevalid`) is reported with source `sdp`, `nextlgsdp.com` is
  added to `/etc/hosts` and sinkholed.
* If the SDP clock sync has not completed within two minutes (a slow network after a
  power cut, say), a valid time from any source, such as one set by hand, ends the wait
  instead, polled every 30 seconds. `nextlgsdp.com` stays reachable until then: blocking
  it with the clock wrong would leave the TV unable to make HTTPS connections until the
  next boot.
* On a restart (warm boot) or when toggling the blocker while the TV is already running,
  `getSystemTime` reports that the time is already valid. The grace period is skipped
  entirely, and `nextlgsdp.com` is blocked immediately.
* With an [NTP server](#setting-the-clock-from-ntp) configured, the first answer it
  gives sets the time as `sdp`, which ends the wait at once.
* An owner's hosts list that names `nextlgsdp.com` or `tv.wiselg.com`, or a name under
  either, gets the same wait, on either tier.
* On webOS 11 the clock servers are `tv.wiselg.com` (see above), and the same wait covers
  every name under it and the Content Store's host when `appInstallService` names one under
  either domain (`us.tv.wiselg.com` on a C5). The ads tier blocks one name under
  `nextlgsdp.com`, `rdx2.nextlgsdp.com` (with LG's regions and the TV's country), which
  sdx hands out as its report upload address on a C4 on webOS 10.3.1
  (`https://US.rdx2.nextlgsdp.com/rdx/9.0.0/`; measured by Glasshouse), so that tier waits
  for the clock too, and never blocks the clock hosts themselves.

### AirPlay's key check

AirPlay's first pairing after each power-on has the TV's AirPlay daemon ask
`com.webos.service.mfi` to check the TV's MFi key with LG, through sdx's
`sdp_airplay` service on `<country>.nextlgsdp.com` (`<country>.tv.wiselg.com` on
webOS 11). With that blocked, `downloadKey` answers -5 and the daemon waits 10 s,
longer than the iPhone does, which says "Unable to Connect": a B4 on webOS 10.3.2,
as reported to Glasshouse (#1434), not measured by Native Tv. The daemon skips
the check while `/tmp/mfi_key_requested` exists, and a power-on deletes that
file but not a directory with something in it. So while the table blocks the TV's
country's clock server (`AdBlockStore::syncAirplayKeyCheck`, run after every
change to the table, at start, when the TV's country is learnt and when the clock
wait ends), that path is a directory holding a folder, `nativetv`, of ours; once
it does not, the folder goes, and the directory if nothing else is in it. A file
the TV left there is replaced by the directory. The key itself is still read from the TV's
secure store. Nothing is read or written where no table is mounted.

### The log upload settings

`option.dbgLogUpload` (true from the factory) and `option.faultLogUpload` (false) are read
by LG's diagnostics uploader, `uploadd`, which refuses to send while either is false;
PmLogDaemon, prosense and remotediag read `faultLogUpload`. LG's menus have no switch for
either (`ui.visible: false`). The Privacy tab's **Log uploads to LG** writes them as
`true` or `false`, which is how LG stores them, where every other switch of the tab is
`"on"` or `"off"` text (`storeAsBoolean` in `lg_settings.cpp`). The section is `uploads`,
so `/api/lgsettings?section=uploads` and `/api/privacy` read it, the one-switch-off
summary lists one that is on under usage reports, and Home Assistant gets no entity for it.

PmLogDaemon writes `dbgLogUpload` at each boot from the answer of sdx's `rdxdev_secure`
service (the debug log whitelist), so it was true again after every start on an OLED77C5PUA on
webOS 11.2.0 while LG's `defaultSettings.json` says false; a C2 on webOS 9.2.2 kept both off
(both Glasshouse's measurements,
[written up here](tv-research.md#lgs-cloud-and-its-uploads-measured-by-glasshouse-oled77c5pua-webos-112-c4-webos-1031)).
So a row with `holdsOff` is recorded when the TV takes an off, in
`lgsettings-held.json` (`{"dbgLogUpload": false}`), and `HttpFrontDoor::reapplyHeldSettings`
reads each recorded setting and writes the off again when it finds it on: 60 s after the
daemon starts (`TVWEB_HELD_SETTINGS_DELAY_MS` shortens that for the tests), hourly, and each
time the TV is switched on. A write that turns it on drops the record, which hands it back
to LG; nothing is written for a setting that reads off, or where the TV does not report it,
or with controls off.

### The owner's hosts list

`POST /api/adblock/custom` takes `{mode, text}` to upload a list, `{mode}` to
change how the kept one is used, and `{clear: true}` to remove it, where `mode`
is `add` or `replace`. It is held to what `/api/control` is (controls allowed,
JSON, same origin) but takes up to 1 MB, where `/api/control` takes 4 KB.
The custom hosts parser in `adblock_store.cpp` keeps the names a hosts file blackholes, or
a plain list's names, lower-cased and once each, and counts redirects and
anything that is not a host name as skipped. More than 10,000 names is refused:
a hosts file is read line by line on every lookup.

Only the names are saved, in `/var/lib/cleantv/adblock_custom.json`, never the
table built from them. `adBlockList` puts them together with the tier's names
from the running version each time the table is written: `add` takes the
tier's names and then the owner's not already among them, `replace` the
owner's alone. The table is rewritten at every start (`checkBootAdBlock`), so
after an update the new version's names are in it without the file being sent
again. Deployment preserves the saved list, as `adblock_hosts` does. `/api/privacy` gives `adblock.custom`:
`mode`, `count`, `updated`, `shared` (names on both lists), `ownCount` (the
tier's own) and `blocked` (the table's total), for the tier in use, or
`ads` while the blocker is off.

## Entity state must come from the TV, not from the command

Entities derive state from the telemetry payload via a `value_template`, so
they re-assert the truth on every tick whatever changed it - dashboard, remote,
the TV's own menus, or Home Assistant.

The display panel switch originally published only when a command arrived over
MQTT, plus a retained `ON` on every connect. Blanking the panel from the
dashboard left Home Assistant showing it on indefinitely. It is now reconciled
against `powerState` each telemetry publish.

So: prefer `state_topic: telemetryTopic` with a template. An entity on its own
topic must be republished from real state every tick, or it is a guess that
holds until someone notices.

`scripts/check-entities.py` resolves every entity's `value_json` paths against a
live `/api/stats`. A renamed field otherwise leaves an entity at `unknown` with
no error anywhere.

---

## Rotating a log the server is holding open

`/var/lib` is flash and nothing trimmed `cleantv.log`, so a broker the TV could
not reach appended a line every five seconds - the retry interval - for as long
as the outage lasted. Two changes: repeated MQTT connection errors are counted
and reported once rather than logged individually, and the watchdog in
`cleantvctl` trims the file at 256k.

The trim keeps one previous generation and truncates in place rather than
renaming. Renaming does not work here: the server writes to a descriptor it
already holds, so it follows the file under its new name and the fresh one
stays empty. Truncating in place only works if that descriptor was opened
`O_APPEND`, which is why `start_app` redirects with `>>` and not `>`. Without
it the server keeps its own offset and carries on writing past the old end,
leaving a sparse file that still reports the size the trim just reclaimed -
measured at 19MB apparent against 3MB allocated, which would send the watchdog
into rotating it on every pass.

---

## Forwarding the logs to syslog

Native Tv can send the logs the Tools tab shows to a syslog server: RFC 5424
over UDP, one datagram a line, as Alloy's `loki.source.syslog` (with
`syslog_format = "rfc5424"`), rsyslog, syslog-ng and Vector take it. It is off
until `server` is set in `config.json`, and changed settings take effect at
Native Tv's next start:

```json
"syslog": {
  "server": "logs.lan",
  "port": 514,
  "hostname": "",
  "sources": ["system", "nativetv"],
  "redact": true
}
```

`hostname` is the name the TV sends as; left empty, it is the device name.
`sources` takes `system` (`/var/log/messages`), `nativetv` (`cleantv.log`) and
`kernel`. The kernel's is not on by default, since following it means running
`dmesg` every 30 seconds.

Forwarding follows the files rather than wrapping `console.log`, so lines
Native Tv never wrote through console go too: libuv's assertions, and the crash
handler's last lines once the watchdog has restarted Native Tv. Every 5
seconds a timer reads what each file gained since the last poll, with the
Tools tab's cursor reads and parsers, so what leaves the TV is what the tab
shows. A read takes at most 64 KB and the next poll carries on: the loop is
single threaded, and a large synchronous read would hold up every HTTP answer
and the heartbeat. `dmesg -r` is read whole every 30 seconds and sent from
after the last uptime sent. It starts in turn with the luna-send children,
with the same gap between starts: on a CX (webOS 5), luna-send children
aborting in libuv went from 1 to 3 an hour to 13 in 47 minutes once `dmesg`
ran every 5 seconds outside that gate. The ring holds minutes of lines there,
so nothing is lost between reads.

Where a start begins:

* Until the boot's system and kernel logs have been sent, a start sends them
  from their beginning. `/var/log/messages` is on tmpfs and starts over at
  each boot. Once the system log has been read to its end and the kernel's
  read, the start leaves `/var/run/cleantv.syslog-boot-sent`, on tmpfs too, so
  a start that dies first leaves none and the next sends them.
* At any start after that, a watchdog restart included, each is sent from its
  end at the time, so a restart does not send the last 512 KB again.
* Native Tv's own log is always sent from its end.

Lines wait, unread, until there is a hostname to send as, the clock reads
2026 or later, and the syslog server's address has resolved.

Each message is `<PRI>1 TIMESTAMP HOSTNAME APP-NAME - MSGID - MSG`, with no
structured data and no BOM:

| Field | Value |
| :--- | :--- |
| PRI | facility × 8 + severity. System lines carry both as text in their third field, such as `user.info`. Native Tv lines are `daemon`, with the severity from their `[INFO]`, `[WARN]`, `[ERR]` or `[DBG]` tag. Kernel lines carry the whole priority in the `<6>` that `dmesg -r` puts first: `kern` for the kernel's own, and its own facility for a line userspace wrote to `/dev/kmsg`. |
| TIMESTAMP | the line's own time. A line dated before 2026, written before the clock synced, is dated by boot time plus its uptime instead. A Native Tv line without a time of its own takes the time of the line before it, or the time it was read when it is the first of a read. Kernel lines are always dated by their uptime. |
| HOSTNAME | `hostname` from the config, or else the device name the server logs as `device detected`, with spaces as `-`. The system's hostname is not used. |
| APP-NAME | the process the Tools tab shows for the line; `kernel` for every kernel line |
| MSGID | the source: `system`, `nativetv` or `kernel` |

A datagram is at most 2048 bytes and a longer line is cut.

`redact`, on by default, takes out addresses, credentials, serial numbers and
the postcode the system log carries in `pqcontroller
NL_PICTURE_PERIODIC_REPORT` lines, as the Tools tab's copy and export do.
`"redact": false` sends lines as they are.

The syslog server's address is looked up at start and again after a send
fails, never for each send, and the socket is `udp4` or `udp6` to match the
address the lookup gives. A failed send is dropped and counted, not queued, as
UDP syslog is everywhere. Native Tv logs one line when forwarding starts and
one at each change of error state. `nativetv_syslog_messages_total` and
`nativetv_syslog_errors_total` on the [Prometheus endpoint](../integrations/prometheus.md)
count what was sent and what was dropped.

---

## Setting the clock from NTP

The time service, `com.webos.service.systemservice`, takes time from named
sources and registers no `ntp` source. With a server set in `config.json`,
Native Tv asks it for the time over SNTP (RFC 4330) and hands the answer to
`clock/setTime` as an `sdp` time. The service then sets the clock, its source
and `timeValid` as it does for LG's own sync, and the ad blocker's
[wait for the clock](#cold-boot-clock-synchronization-nextlgsdpcom) ends.
The Server tab's switch under Advanced writes the same setting: `setNtpServer`
saves a server and switches it on, and `setNtpEnabled` switches it on or off
with `ntp.enabled`, keeping the server. Both restart the client at once,
answering after its first sync so the tab shows whether the server answered.

```json
"ntp": {
  "server": "time.lan",
  "port": 123
}
```

The server is asked at start, hourly, and when the TV switches on. Until an
answer is used, and after a failure, it is asked every 30 seconds. An answer
is not used when:

* it is not a server reply;
* the server is not synchronised: stratum 0, above 15, or leap indicator 3;
* it does not echo the request's transmit time, or has none of its own;
* the round trip took longer than a second;
* the time it gives is before 2026.

A time within a second of the clock is left alone, except for the first answer
of each start, which is always handed over.

`clock/setTime` takes whole seconds. Each call carries the monotonic time of
the server's answer, and the service adds the time since then. Native Tv logs
one line when it starts, one each time it sets the clock, and one at each
change of error state.

The service can accept a time and leave the clock where it was (a TV
reported to Glasshouse took every hourly set and stayed about 6940 s out, see
[the time service's sources](tv-research.md#the-time-services-sources-webos-443-b8-webos-922-c2)).
So after each set `time/getSystemTime` is read back. A clock still 5 s or more
from the time given is reported as not taking it, with the source the TV then
reads from, is counted as an error and not as a set, and is tried again at the
next hourly sync. The Server tab's status (`/api/update`) carries how far out it
stayed as `ntp.notTakenS`.
With no answer from the read-back, the set counts as done.

---

## Counting watch time

`history_recorder` counts, while it is switched on, how long the screen
is on with each app or input in front. It follows the live `power` and
`application` subscriptions, and starts the `application` one itself, which the
MQTT bridge otherwise starts only with a broker. Off, or on with the panel off,
is counted as nothing and as `screen_off`, and LG's screen saver as
`screen_saver`, from tvpower's Screen Saver state: the foreground app stays
the one it draws over. Home Assistant's watch-time sensors leave both out.

Each change closes a segment measured on the monotonic clock. The wall clock
places it: it is often wrong for a while after boot, until the broadcast time
or NTP sets it, so a segment that closes before the clock passes 2026 waits in
memory and is placed back from the monotonic time once it does.

Segments are kept as seconds per UTC hour, a file per UTC month in
`/var/lib/cleantv/history`, so storing them needs no time zone. Files are written
every 10 minutes while counting, at once when the screen or the TV goes off, and
on SIGTERM. Those more than 13 months old are deleted.

The dashboard groups the hours into the browser's days. Home Assistant's
"today" uses the TV's offset from UTC, worked out from the `localtime` and
`utc` that `com.webos.service.systemservice/time/getSystemTime` reports
together, read hourly. With no reading it is UTC.

## Screen-time limits

`screen_time_enforcer` reads today's time per app and input from watch
time, so it needs the history recorder running and the TV's offset from UTC read: the
day starts at the TV's local midnight, to the whole UTC hour, as Home
Assistant's "today" does. It checks every 30 seconds and at each change of
power, screen or app, after the history recorder has counted it. The whole TV's limits
come before an app's. At a limit it shows a toast through
`com.webos.notification/createToast` and acts a minute later only if the same
limit is still due, so turning the screen off or leaving the app in that
minute cancels it. Each warning is shown once per local day.

A toast sent as the screen comes on is not shown while the panel wakes (C4,
webOS 10.3.1), so after the screen comes on the check waits 5 seconds. The TV
reports itself on before its screen does, so a TV switched back on after the
daily limit or bedtime switched it off gets its toast once the screen is on,
the screen off 10 seconds later, and the TV off after 5 minutes, unless the
limit has been changed by then. That the limit switched it off is kept in
`/var/lib/cleantv/screentime.json`, with the local day of the daily limit or the
day its bedtime began (`{"switchedOff":{"bedtime":"2026-11-19"}}`), until the
limit no longer applies, another day's limit or bedtime does, or the settings
are changed, as a C5 (webOS 10.3.1) shuts down fully and starts the server
again when switched on. A TV kept off through the day and switched on in the
next bedtime gets that bedtime's toast and minute. A marker written without its
day, as up to 0.126, is dropped at start.

Turning the screen off over LG's screen saver does not hold, so when it is
showing, Back dismisses it first and the screen goes off 1.5 seconds later.
Either way, a screen still on 3 seconds after is turned off once more, and no
more, as on LCD sets `turnOffScreen` fails or does nothing. Checks wait
meanwhile, as the screen saver closing reports the screen on, and go on once
the screen is off or the second try is over. Changing the limits or stopping
the server drops a screen-off or power-off under way, Back key press included.

The idle power-off (`screenTime.idleMinutes`) runs in the same enforcer but needs neither the limits switched on nor watch time. The
enforcer keeps the time of the last sign of activity on the steady clock: a key press that the remote reader
(`remote_buttons`) reports, a change of the `application` or `audio` group, the TV reporting `Active`, and every
check at which an HDMI input is in front or the `media` group says `playing`. When the time since it passes the
chosen one it shows a toast and switches the TV off a minute later if nothing has reset it; the power-off is the
screen-time limits' own, so it needs `allowControl` and `allowPower`. The raw presses of some remotes do not reach
`/dev/input` (see "Native key filters" in [tv-research.md](tv-research.md)), which is why app, input and volume
changes count too.

## Volume ceiling

`volume_ceiling_enforcer` listens to the `audio` group of the live state, the same
subscription the Overview's volume reads, so a change from any source arrives as an event:
the remote's keys, an app, the dashboard, MQTT. It sets the volume back with
`com.webos.audio/setVolume` when it is over the limit for the TV's local time
(`service/volume_ceiling.cpp`), one request at a time, and checks again on the next event or
every 30 s, which catches a night window that starts under a volume already set.

The command goes through the command policy under its own resource, `volume-ceiling`, so that
it does not collide with a person's `audio-volume` command in the dashboard (a busy resource is
refused, not queued). A refusal of the kind LG gives an external sound device ("Current Scenario
doesn't support volume") holds the enforcer off for five minutes. The start-up volume is set 3 s
after the screen comes on, for the audio service to be up, and once at start-up when `/proc/uptime`
is under 180 s: a C5 on webOS 10.3.1 shuts down fully and starts the server again as it comes on, so
it sees no change of power. The TV's clock before 1 January 2026 is taken as unset, and leaves the
night window out. Nothing is cached: the settings the front door saves are handed to the enforcer
on the loop.

## Typing into the TV's text fields

`POST /api/keyboard` (`service/keyboard.cpp` maps the request) calls LG's text-input
service, `com.webos.service.ime`: `insertText` with `{"text", "replace"}`, `deleteCharacters`
with `{"count"}` and `sendEnterKey`, through the command policy under the resource
`ime-keyboard`. LG's
[reference](https://webosose.org/docs/reference/ls2-api/com-webos-service-ime) documents the
three, with `replace` a boolean, which is how it is sent; that reference's own text for
`insertText` is a copy of another method's, and a TV was not available to try them, so only
the stand-in `luna-send` has answered them. Text longer than 256 characters, or with a control
character (a line break presses Enter in some fields, which is what the enter action is for), is
refused before it reaches the TV. The TV's refusal, with its `errorText`, comes back as
`{"ok":false,"error":...}` with status 200, as `/api/control` does. The service also has
`registerRemoteKeyboard`, which tells when a field gains focus; it is not used, so the page
cannot tell beforehand whether a field is open.

## Exporting the block list

`GET /api/adblock/export` builds the names with `adBlockExportNames`, which is `adBlockList`
at the tier (the current level, or ads while off) with the update servers when updates are
blocked, and formats them with `adBlockExport`. It uses `sdpGraceActive` false, so the
`nextlgsdp.com` hosts are in the full tier, which the TV itself leaves out for a while after
a start. A hosts file and a Pi-hole list match exact names, as the TV's table does, so the
regional names (`gb.info.lgsmartad.com` and the like) are listed one by one; an AdGuard
rule also matches subdomains. The page's links carry the token as `k=`, as a download
cannot send a header.

## Reading the Magic Remote's battery

LG's pairing file has only the remote model's battery thresholds, so
`remote_battery` reads the level from the remote's Bluetooth
Battery Service. The remote sleeps soon after it is put down, and one asleep
is not woken for this, so the read waits for it to wake, from
`com.webos.service.mrcu/getConnectionStatus` subscribed: the first wake after
the TV switches on, then one at least an hour after the last read, or five
minutes after a failed one. A check every 10 minutes covers a remote kept
awake. The subscription's updates are trusted for whether the remote is a
Bluetooth one: asked once, the same method says it is not. On webOS 4,
`com.webos.service.mrcu/getDeviceInfo` has the charge in `batteryLevel`, so it
is asked first, and no Bluetooth connection is made where it answers; webOS 9
and later answer `"-"`. The Bluetooth read is made only on webOS 9 and 10, where
it has been tried: on a webOS 5 TV the remote lost its pointer and some buttons
after waking once it began, until a reboot. Elsewhere the remote's battery is
not shown. lginput2 holds the remote's own connection, and the
Bluetooth service reads the service only over a GATT connection of its own, so
each read there is
`gatt/connect`, `gatt/discoverServices`, `gatt/readCharacteristicValue` by the
`clientId` that connect returned, then `gatt/disconnect`, which is made
whatever failed after connecting. A plain level in the pairing file, should
an older TV write one, is used until the remote has given one.
TV-RESEARCH.md has how this was found.

## Checking for a newer release

`service/release_check` fetches
`github.com/ihtisham1211/native-tv/releases/latest/download/<id>.manifest.json`,
the file `scripts/build-ipk.py` writes and the Homebrew Channel workflow attaches
to each release's draft, before it is published (a pre-release is never "latest"). The manifest has to
name Native Tv's app id, an `x.y.z` version and a 64-digit SHA-256; the release
and `.ipk` links are then built from that version, not read from the file. The
request is libcurl through `AppPackageFetcher`, cancelled after 20 seconds, and
the manifest is read to 64 KB. A server built from a clone reports its version
without the `+commit` suffix, and says it was built from source.

The result is reported in `/api/update`'s `release` block (the route is the
shared server status, not an update route), with the state of an update in its
`update` object. The package's SHA-256 comes from the same release as the
package, so it detects a corrupted download but proves nothing about who
published it.

## Installing a release from the Server tab

The `installRelease` action of `/api/control` (an admin action: the PIN's
session is needed when one is set) starts `service/release_update`'s
`ReleaseUpdate` on a worker thread, with the version the dashboard asked the
owner about; it is installed only while it is still what the last check found.
`daemon/release_update_steps` holds the steps, which the unit tests replace:

1. **Read.** The release's own manifest, `releases/download/v<version>/<id>.manifest.json`
   (not the latest link, which may have moved), is read by the same libcurl call
   as the check and must name this app, this version, this version's package file
   (`<id>_<version>_all.ipk`, which is also the only name it is downloaded as) and
   the same SHA-256 the check showed.
2. **Download.** To `/media/developer/temp/nativetv-update` (`TVWEB_UPDATE_STAGING`
   moves it, for tests), through `AppPackageFetcher::downloadHttps` with its size limit set from the free
   space (a third of it, at most 256 MB). The progress is the bytes written.
3. **Verify.** The file's SHA-256 against the manifest's. `AppInstallExecutor`
   then compares it again, before it calls `dev/install`.
4. **Install.** `AppInstallExecutor` with `allowNativeTv`, which `AppPackagePolicy`
   otherwise refuses for Native Tv's own package (the Homebrew Channel's stays
   refused: `dev/install` strips the root a package's services were given, and
   this package has none). The staged file is deleted afterwards, as the installer
   needs the room.
5. **Apply.** After the app's `payload/cleantv/VERSION` is the new version (waited for
   up to 30 s, as `dev/install` can finish after luna-send gives up), the app's
   `payload/install.sh`, found by `/var/lib/cleantv/.from-homebrew-channel`, is started with the argument `update`, in its own
   process group with its output in `update.log`. It restarts this server,
   so the step only returns when it did not: the installer's last line says why, and
   a server it left running reports that it did not restart. A shutdown stops the wait
   rather than holding the restart.

`install.sh` is where the swap is made safe.

- **One run at a time.** It takes `/var/lib/cleantv/.install.lock` first, a symlink made
  with `ln -s`, which is atomic and whose target, `pid:boot_id`, says who holds it. A
  lock whose pid is gone, or is from another boot (a power cut, or a pid since given to
  something else), is taken over, and only the stale one is removed. A run that finds a
  live holder answers `{"ok":false,"error":"an install is already running"}`. The traps
  that release it are set before it is taken, so a signal cannot leave it behind.
- **The old files are kept.** Before it replaces anything it links the files it is about
  to replace into `.previous` (hard links, copies where a link cannot be made), which is
  safe because the new ones go in by rename and leave the old inodes alone. It goes
  ahead only when all are kept.
- **Up means kept running.** After the restart it waits for the heartbeat file
  (`/var/run/cleantv.beat`, which `cleantvctl` removes when it stops a server and the server
  writes when it has finished starting) for up to a minute. Then, for
  `TVWEB_UPDATE_SETTLE_SECONDS` (12), it needs the pid in `/var/run/cleantv.pid` to stay
  the same and alive and the heartbeat to stay there: a daemon that reaches its event loop
  and dies, or is started again by the watchdog under another pid, is not up.
- **Putting back.** Without that, or if the files did not take, it puts the kept files
  back by rename, restarts, and writes the reason to `.update-failed`, which the restored
  server reads at its next start and shows. Opening the app afterwards does not try again
  (the launch page runs it with no argument, and it leaves the old server running while
  `.update-failed` names the version it carries); the server's update passes `update`
  and does. It is the same script the app's launch page runs, so a package installed by
  hand is also undone when its server does not start. The data files (`config.json`,
  `home.json` and the rest) are never among the files it replaces. The new server may
  have started to change them before it failed, which is the one thing this does not
  undo.

The staging folder is opened with `O_NOFOLLOW` and checked with `fstat` (the server's own
user, no group or other write bits) before the package is made in it with `openat`, and
the same check guards emptying it. The manifest and package come from
`AppPackageFetcher::downloadHttps`: https only (http only to `127.0.0.1`, for the tests),
redirects only to https, five at most.

One update runs at a time. While it works an app install is not started or confirmed
and `restartServer` is refused; an update is not started while an install works or an
upload is held. An MQTT command cannot start one (`routeMqttControlTopic` and
`executeMqttControl` both refuse it). `update.log`, `.update-failed` and `.previous` are listed in
[What the dashboard changes](../administration/tv-changes.md).

`update.check` in `config.json` (off by default; the key the backups already
carry) switches the daily check on. It reuses `DailyBackupScheduler`: five
minutes after start and then hourly, running `checkReleaseIfDue` off the loop
thread. A check is due when none has been made in this run, a day after the last
answer, or an hour after a failed one. The time is monotonic, so a clock set by
NTP cannot age or rejuvenate a check. The last answer is kept in memory only; a
restart checks again, once.

## Settings backups

`service/backup` makes a JSON file of the LG settings `lg_settings`
has rows for, in its promotions, sound, devices and hdmi sections, and of an
allowlist of Native Tv's own settings. A restore reads the TV's rows first and
sets, through `lgsettings.set`, only those this TV has, that differ, whose
value it offers (its choices and ranges are narrowed per TV) and that LG does
not grey out now. The Native Tv part goes through the same allowlist and
`writeSettings`, and a change restarts the server, as saving settings from the
dashboard does. `POST /api/backup` is held to the same checks as
`POST /api/settings`: controls allowed, JSON, and from the dashboard's own origin.

A backup lists the developer apps, those whose `folderPath` in `listApps` is
under `/media/developer/apps/`, less the Homebrew Channel and Native Tv's own.
A restore installs none: those the TV lacks and the catalog has go to
`/var/lib/cleantv/restore-apps.json`, which survives the restart a restore may
make, and the Apps tab installs them one at a time as catalog installs with
`auto`, so a preview with a choice in it waits for the person. A file anyone
could edit decides nothing installed or given root on its own.

## The checks

`scripts/` holds the static checks. Most need nothing but the repository and
run in CI alongside `shellcheck`; `check-entities.py` reads a captured
`/api/stats`, one per fixture TV in `native-tv/tests/fixtures/tv/`.

| Check | What it catches |
| :--- | :--- |
| `check-ui-ids.py` | An id the dashboard reaches for that no element defines. |
| `check-screensavers.py` | QML newer than the `import QtQuick` line it declares. |
| `check-drift.py` | A documented entity count the code has moved past, and an asset `deploy.sh` would never install. |
| `check-strings.py` | Dashboard text without a key. |
| `check-entity-stability.py` | A Home Assistant entity of the last release that has gone. |
| `check-entities.py` | An entity template naming a field the telemetry no longer has. |

---

## Versioning and server deployment

The daemon formats the server version with matching `build.json` metadata (`displayVersion`). TV server releases are installed by `native-tv/lifecycle/deploy.sh` or by installing the Homebrew Channel package; the current server does not check, install or roll back its own releases. See [Updating](../getting-started/managing.md#updating) for the supported deployment paths.

---

## Installing apps from the catalog

`app_catalog` merges the Homebrew Channel catalog with `listApps`, and `install_jobs` runs one install job at a time. The catalog is `https://repo.webosbrew.org/api/apps.json` plus any `apps.repos`, paged as `apps/<n>.json`, cached for an hour, and each entry needs an https `ipkUrl` and a 64-digit sha256 or it is dropped. `/api/apps/catalog` answers the Homebrew Channel's in `apps` and every added catalog's together in `others`, each app naming its catalog in `repo`, so an id in both is listed in each; an install names the catalog in `repo`, and the install status reports it, so the dashboard shows the job on that row. The TV app lists `apps` only. `POST /api/apps/install/repos` adds a catalog, after reading it, or removes one, rewriting `apps.repos`; a GitHub repository page given as the address means `raw.githubusercontent.com/<owner>/<repo>/HEAD/repo.json`. Update detection uses the version comparison in `app_catalog`, which compares four numeric parts.

### The install service

The call is `luna://com.webos.appInstallService/dev/install` with `{id, ipkUrl: <local path>, subscribe: true}`.

**Completion is `statusValue` 30 with `details.packageId`.** The service does not necessarily send `state: "installed"`, so waiting for that alone can hang on a finished install; both are accepted. Failure is `returnValue: false` (text in `errorText`) or `details.errorCode` (text in `details.reason`).

**`luna-send` is spawned directly, not through `luna.Subscription`.** The subscription's close handler reconnects, and a reconnect would issue the install a second time. The child is killed on success, failure, timeout and server exit. The service keeps working after `luna-send` is given up on, so a timeout (120 s) checks `listApps` for the expected version before reporting a failure. Cancelling is possible only before the install starts; killing `luna-send` does not stop one in progress.

**`dev/install` kills the package's services.** The Homebrew Channel and the dashboard's own package would lose root that way, so the installer refuses both and leaves them to update themselves.

### Root

Elevation runs `/media/developer/apps/usr/palm/services/org.webosbrew.hbchannel.service/elevate-service <service>` once per service in the package. The argument is a service name, not an app id, and each name must pass the same id rules as the install. The script is absent without the Homebrew Channel, which is how the installer knows to refuse the option.

A reinstall rewrites the `luna-service2-dev` files that elevation changed, so root is gone after every update. `/var/lib/cleantv/elevated.json` records the services that were elevated, and a catalog update of the package is elevated again for those services whether or not the box was ticked. A `url` or `file` package is never elevated again from it.

### Staging and space

The package is staged in `/media/developer/temp/nativetv-install/`, not `/tmp`, which is RAM-backed. Free space is read with `statvfs` on that directory. After the download, twice the package size must be free on top of the staged file, for the installer's unpacking and the installed copy. The check is skipped when `df` cannot be read. The size limit is 512 MB.

### Reading the package

The package is hashed as a stream and read as a stream; it is never held in memory or unpacked to disk. The parser is bounded because the file is untrusted until it has been checked:

* The `ar` archive must hold exactly `debian-binary`, `control.tar.gz` and `data.tar.gz`, once each, every member inside the file. Odd-length members are padded to even, and the last may omit the pad.
* Each tarball is gunzipped as a stream and abandoned once it unpacks past its cap: 1 MB for the control tarball, 2 GB for the data tarball. A header checksum is verified on every entry, at most 20,000 entries are read, and `appinfo.json` may be at most 64 KB.
* A GNU long-name entry (`L` for a path, `K` for a link target, which GNU tar writes for anything over 100 characters) gives the next entry its path or target, and that entry is then checked like any other. One is at most 4,096 bytes; one with nothing after it, two of a kind in a row, or an empty one is refused as a damaged archive. Pax (`x`, `g`, `X`) and base-256 size entries are refused rather than interpreted, as are entry types other than files, directories and links, and any path that is absolute or contains `..`. A tar that has data after its end-of-archive blocks is refused, and so is an `ar` member of the tarballs under 18 bytes, which cannot be gzip.
* A link (symbolic or hard) is accepted only at least one level inside `usr/palm/{applications,services}/<id>/`, with a target that stays in that `<id>` directory, and no later entry may sit at or below a link's path. The path rules look at names, so a link that left its directory would let a later entry land where they never looked.
* Only `usr/palm/applications/<id>/` and `usr/palm/services/<name>/` are read. Of the data, only `appinfo.json` is kept, plus the first 20 bytes of binaries in a service or an app's `bin/`, whose ELF `e_machine` is compared with that of `luna-send` or node. `uname -m` is not used, because some models report aarch64 with a 32-bit armhf userspace.
* Every app and service id must be the package name or begin with it followed by a dot, and none may be under `com.webos.`, `com.palm.` or `com.lge.`, protected, or already present in a system app directory.

### Job file and recovery

The job state (`downloading`, `verifying`, `awaiting-confirm`, `installing`, `elevating`, `installed`, `error`) is written to `/var/lib/cleantv/install-job.json` at every step. At boot the staging directory is always cleared, and a job file in one of the unfinished states is reported as `interrupted`, which tells the owner to check the app list. The job is not resumed, since whether `dev/install` completed is unknown. An unconfirmed preview expires after ten minutes and its staged file is deleted. `isBusy()` (any unfinished state, including `awaiting-confirm`) stops another install from starting; `isWorking()` (`downloading`, `verifying`, `installing`, `elevating`) is what settings saves, network switches, restarts and `install-app.sh` wait on, so an open preview holds none of them. An app that came from the LG store (under `/media/cryptofs/apps`) is replaced only with a separate confirmation, since store updates stop afterwards.

### Installing from a URL or a file

`POST /api/apps/install/url` takes `{url, sha256?}` and `POST /api/apps/install/upload` takes the package as the request body. Both come after the Host check and the token check, and both are refused with 403 unless the daemon finds a reason (reported as `sideloadVia`): `apps.sideload === true` (`validateSettings` drops the whole `apps` section, so only `POST /api/apps/install/sideload {enabled}`, the Apps tab's switch, or the file sets it), a configured token, or a loopback remote address. `GET /api/apps/install/status` reports `sideload` and `sideloadVia` (`config`, `token`, `tv` or `null`) so the page can explain how to enable it.

A URL goes through `fetch.validateUrl` (http or https, 2048 characters, no whitespace or control characters) and an optional 64-digit sha256, then `installer.start({source: 'url'})`.

An upload is refused before any of it is read unless:

* the type is exactly `application/octet-stream`, since `multipart/form-data` is a simple request that needs no preflight (415);
* `Content-Length` is present and `Transfer-Encoding` is not (411), and the length is a positive integer (400);
* the length is within the 512 MB cap (413), no job or other upload is running (409) and three times the length is free on the staging directory, when `df` can be read (507).

`postGuard` holds the content type and Origin checks that `readJsonBody` shares. `installer.prepareUpload` makes the checks above, clears leftovers from the staging directory and reserves `upload-<random>.ipk` there; a reservation also makes other installs refuse, since a job's cleanup empties the directory, and lapses after 30 minutes without upload data. The route writes the stream with `req.on('data')` and a `fs.createWriteStream`, pausing the request until `drain`. The file is deleted when the connection aborts or closes early, on a write error, and when the byte count differs from `Content-Length`. A complete upload is handed over as `installer.start({source: 'file', path})`, which accepts only a path directly inside the staging directory.

The preview carries `source` (`catalog`, `url` or `file`) and the package's sha256. For a `url` or `file` source the page asks again before elevating, naming each service that would run as root, and the confirm request must carry the same list as `confirmRoot` or the installer refuses. `willElevate` tells whether a catalog update will be elevated again from `elevated.json`; the on-TV page offers the root switch for catalog packages only.

### Exclusion

While a job is in a running state, `HttpFrontDoor::restartServer` waits, which covers every restart path including the one over HTTP and MQTT. The routes that write the config and then restart (settings save, network access, phone setup) check first, so that nothing is written for a restart that will not happen. A new install job and a server restart are each serialized against installation work.

---

## Home Screen Tile Hiding & Cold Boot Sequence

Home screen bloatware tile hiding allows built-in or preloaded system apps (which lack uninstallation mechanisms on the Luna bus) to be removed from the launcher view without modifying the read-only rootfs (`/`).

### Non-Destructive Manifest Bind-Mounts
1. **Manifest Overrides**: For each hidden app ID, `app_tile_manager` stages a modified `appinfo.json` in `/var/lib/cleantv/appinfo-overrides/<id>.json` with `"visible": false`.
2. **Multi-Base Probing**: Overrides are bind-mounted over every discovered location for the target app manifest (prioritizing `/media/system/apps/usr/palm/applications` for OTA-updated system apps, followed by `/usr/palm/applications` and flash mounts `/mnt/otncabi` / `/mnt/otycabi`).
3. **SAM Refresh**: SAM (Surface Application Manager) reads `appinfo.json` only when it scans. It also scans when configd's `profile.blockedAppList` changes, which LG uses to block apps by region, so `sam_rescan_manager` adds an id no app has and then puts the list back exactly as it was: nothing is blocked, and SAM rereads every `appinfo.json`, overlays included, in about 2 s without restarting (on a C2 running webOS 9.2, its pid was unchanged). configd saves the list back as a user-defined value, kept across reboots and with no call to remove it, so it stays at LG's value as of the nudge even if LG's own list later changes with a firmware update or a new country. Each caller then checks SAM reports the change (`getAppInfo` visibility, or the screen saver's type). Where the TV has no such list (webOS 4) or SAM does not catch up, `app_tile_manager` restarts SAM as before (`killall -9 LunaExecutable` and `systemctl kill -s 9 sam.service` on systemd / `initctl restart sam` on Upstart). The boot hook does the same in shell. The restart was the one thing every black-picture report in #366 had in common. sam ignores that list on webOS 10 (a C2 on 10.3.1), where `samrescan.rereadApp` asks it for one app instead with `blockSystemApp` followed by `releaseBlockSystemApp`; the screen saver switch uses that first, tile hiding does not yet. An app is never blocked where sam has no `releaseBlockSystemApp`: a release of the app is asked first, which changes nothing where it is not blocked, and an "Unknown method" answer, or none, blocks nothing and leaves the caller to fall back. The answer is kept for the next app.

### Cold Boot vs. Quick Start+ (Standby)
- **Normal Usage (Quick Start+)**: LG webOS defaults to Quick Start+ (Active Standby / Suspend-to-RAM). When the TV is powered off and on with the remote, the Linux kernel, active bind-mounts, and SAM remain running in memory. The overrides remain intact, and hidden tiles never appear.
- **Cold Boot (Full Reboot / Power Loss)**: On a true cold boot, webOS boots from an early checkpoint/snapshot (CRIU), displaying the Home screen (`com.webos.app.home`) before late userland root hooks run. The Home screen briefly shows the stock tiles for a few seconds until the Homebrew Channel's autostart runs `/var/lib/webosbrew/startup.sh` &rarr; `run-parts /var/lib/webosbrew/init.d/50-cleantv` (about 46 s in on a B3, webOS 10.3.2; [what starts it](tv-research.md#what-starts-the-boot-hook-and-when-b3-webos-1032)).
- `50-cleantv` reapplies the bind-mounts from `/var/lib/cleantv/hidden_apps` in ~50ms and respawns SAM, at which point the Home screen drops the tiles from view. This brief appearance on cold boot is architectural to webOS's read-only root partition: root hooks run safely in user space without modifying rootfs systemd units.

---

## LG Launcher Layout

The Apps tab's **LG launcher layout** switches parts of LG's Home screen off by
changing the home app's own layout file, which the app reads only when it
starts. `home_screen_manager` has one implementation per home app and uses the first
that supports the TV; a TV with none has no Home screen section.

**webOS 9**. The QML home app reads
`home_layoutShelfView.xml` from `/mnt/lg/cmn_data/manifest/` before its built-in
copy. A copy of LG's layout without the parts switched off is written there, and
the home app restarted. Killed, the TV restores the app from its CRIU checkpoint
with the old layout, so the checkpoints in `/tmp/checkpoint` and
`/mnt/lg/cmn_data/checkpoint` are deleted first and the TV makes new ones. The
file survives a restart and a power cut; deleting it puts LG's layout back.

**webOS 10** (experimental). The Flutter home app
reads `home.xml` from its assets folder on the read-only system and nowhere
else, so an overlay mount lays a changed `home.xml` from `/tmp/nativetv-home`
over that folder, leaving every other file LG's. The parts are the side buttons
(`globalline`, shrunk to 0 by 0 after the banner: taking it out left the screen
black), the Quick Cards (`qcardList`) and the recommended shelf
(`recommendedShelf`); the banner takes the height of the rows taken out, so the
apps row stays at the bottom. The home app runs as
`flutter-client -i com.webos.app.home`, so it is found by that argument pair in
`/proc/<pid>/cmdline`, checked again just before it is sent SIGTERM, and other
Flutter apps are left alone; a failed restart is reported to the dashboard. The
mount goes with a restart of the TV, so `reapply()` mounts it again when the
server starts, and does nothing while it is still mounted. The choices and a
copy of LG's `home.xml`, which cannot be read while the overlay covers it, are
kept in `/var/lib/cleantv`. Offered only on 10.x, where `/proc/filesystems` lists
overlay and the layout is one recognised from #612's dumps, and only once
`allowHomeLayout` is set.

**Putting it back.** **Put back LG's Home screen**, switching the experimental
feature off, or `cleantvctl restore-home` before uninstalling, deletes the webOS
9 file or takes the webOS 10 overlay away, and restarts the home app.

## TV themes

A theme is a palette plus `look` values (`native-tv/design/themes/<id>.json` over `tokens.json`); `tools/gen_tokens.py` writes them as `Palette` structs and the references `color::`, `alpha::` and `look::` that every screen reads, so a screen's code does not know the theme. `kit::useTheme(id)` copies a palette into the one in use. It also writes `core/themes.hpp`, the list of ids and names that the daemon and the client's Settings share.

The daemon keeps the theme in `config.json` as `tvTheme: {id, suggested}` and changes it with `/api/control` `setTvTheme` (an id the list does not have is refused). It is read fresh from the config file, not from the copy loaded at start, and appears in `/api/update` (with the list, for the phone's Server tab), `/api/caps` (for the client's first frame), the Home catalogue (the read an open client repeats, so a change from the phone arrives) and the setup state (the TV's Settings row). `suggestTvTheme` is added to the catalogue, until answered, when the panel is OLED (the config's `panel`, the panel type marker, or the model the stats collector read) and the theme is still the default.

The client applies the theme in `Application::followTheme`, from caps and from every catalogue answer, through the optimistic layer so a choice still being saved is not undone by a read made before it. The picker (`ui/theme_screen.cpp`) saves with `optimistic().set` and puts the old theme back on a refused save or an unconfirmed Keep sheet. The drift moves the scene in `Application::buildFrame`, with the pointer hits.

## Native Tv Home

`home_orchestrator` and the `home_*_manager` modules run a home screen of Native Tv's own in place of LG's, opt-in
from the dashboard's Home tab (webOS 9 and 10; webOS 11 unless `allowExperimentalHome` is false). Native Tv Home is the native
client itself (`cleantv-tv`), which sam starts under LG's Home's own id, so the Home key opens it as it opens LG's Home: pressed on
Native Tv Home it changes no window, and from an input Home is on screen 390 ms after the press with nothing in between (an
OLED83C6HUP, webOS 11.2.0; [research](tv-research.md#native-tv-home-as-lgs-home-c6-webos-1120)). Earlier releases held the place
with a black web page that opened the client as the Native Tv tile's app, and the TV showed that page for 105-115 ms at every
press, a black blink. There is no web page for Home; the client's Home screen is all of it.

Where Native Tv Home cannot start, the server starts without it and
logs why, rather than not starting at all (on a G5 a missing Home module had
kept the dashboard and MQTT down, #865). The daemon then runs
`cleantv-daemon --release-home`, as the boot hook does when sam refuses the
takeover, since the boot hook may already have put Native Tv Home in LG's
Home's place with no server to serve it. The Home routes are not served, and uninstalling from the Homebrew Channel
keeps the server, since it cannot tell whether Native Tv Home holds LG's
Home's place.

Switched on, `home_takeover_stager` stages it in `/var/lib/cleantv/home-takeover`:
the client's files from the dashboard app's payload (`assets/dashboard-app`,
the executable with its libraries, assets and licences, without that app's
manifest and installer), a start script, `nativetv-home`, and an
`appinfo.json` naming `com.webos.app.home` (type `native`, `main`
`nativetv-home`, `visible` false, `appCategory` `["home"]` as LG's has it).
sam starts a native app under LG's Home's id itself, as root, without the
jailer and with no `APPID` in its environment; LG's SDL names the window from
`APPID`, and without it the window is never shown, so the script sets it and
`exec`s the client. The client opens on its Home screen, as for any launch
that does not name another (`platform/client_launch.cpp`; sam's parameters
carry `nid` `com.webos.app.home` and `launchType` `homeKey`), and registers
with sam, so later presses reach it as relaunches. The manager bind-mounts the directory over
`/usr/palm/applications/com.webos.app.home`, and has sam read it again
(`sam_rescan_manager`): with the nudge on webOS 9, and with a block and release
of the one app on webOS 10, which ignores the nudge. On webOS 10 the Home
button opens the default app of the `home` category, which sam takes from that
`appCategory`; without it the button does nothing
([research](tv-research.md#native-tv-home-on-webos-10-g5-webos-1031)).
A server finding it mounted with a manifest sam has not read, as after an
upgrade or an interrupted reread, checks sam's copy and has it read again. If sam
does not report the app as native, started by `nativetv-home`, in the home
category, LG's Home is put back and the switch fails.
The native client in that place has been tried on webOS 11.2.0 only. webOS 9
and 10 take the same steps; LG's Home is a native app there too (webOS 9's
own, webOS 10's a Flutter runner), and earlier releases put a web page in its
place on both, so the mount, the reread and stopping the old instance are
the tried part, and sam starting a native app under the id is not.
Everything on the TV that means Home opens that id: the
Home button (surface-manager, `hotKey`), Back out of the last app (sam's
`last_input_handler`), waking on Home (`bootManager`), so all of them open
Native Tv Home, with nothing to correct afterwards and no setting changed
([research](tv-research.md#replacing-lgs-home-under-its-id-webos-922-g3)).
The staged copy is brought in line with the release's client at every
takeover, server starts included, without a remount. A file whose size, time
and mode match its source is taken as current; any other is compared and, if
it differs, replaced by rename, so a client running from the copy keeps the
files it mapped. What the copy does not have (an earlier release's web page
and its picture) is deleted, and the manifest is written last. A Native Tv
Home still running from replaced files is stopped unless it is in front; one
in front runs them until it next starts.

The order matters. sam tells a native app from a web one by the manifest it
last read, and switching it while the old instance runs leaves it unable to
close that instance or start the new one, with the screen black. So the mount
changes and sam reads it first, and only then is the old instance stopped:
LG's process is killed, an earlier release's web page is ended through
WebAppMgr's `killApp` (`closeByAppId` only sends it to the background), and
giving the place back ends Native Tv Home's process
(`HomeScreenManager::stopNativeTvHome`, found by its executable and `APPID`). Where that
instance was in front, sam's `last_input_handler` opens Home again about a
second later, as the new app.

The boot hook (`50-cleantv.sh`) mounts it again about 25 s into a cold start
(31 to 36 s on a G5), before its other mounts, and stops LG's Home where it has
started by then; the server does the same at its start, for a hook that did
not run. Until then anything that opens Home opens LG's. With LG's
`homeAutoLaunch` on, bootd opens LG's Home about 14 s into every power-on, so
while Native Tv Home is on the server switches it off, keeping the owner's
value as `lgAutoLaunch` in `home.json` and putting it back on switching off.
bootd then opens the last input instead. Where it was on, the hook launches
Native Tv Home once mounted, if the power-on reason is one bootd opens Home
for and the app bootd logged as foreground (`/var/log/bootd.log`) is an input
still in front; it then starts the server without its 5 s wait, as the page
shows the Native Tv mark until the server answers. Switched back on before
it had powered off, the TV wakes from Active Standby without a boot, so the
server opens Native Tv Home instead, 1.5 s after the wake, while the first
input is still in front. A source choice, standby, switch-off or server stop
cancels that launch, including while the power-on reason is being read.
Auto launch is held off only after a successful takeover; a refused takeover
puts its saved value back. Switching off waits for any pending settings work
before restoring it, and an already-off value needs no write or snapshot.
With Quick Start+ on, a power-on resumes the TV with the mount in place, and bootd opens
Native Tv Home only while auto launch is on, so there the owner's value is
put back; Quick Start+ is read at server start and at each switch on or off,
and an unreadable value, as just after a wake, changes nothing. Where the owner chooses **Hide LG's Home while the TV
starts** (`hideLgHomeAtStart` in `home.json`, off by default, since it outlives
Native Tv), LG's layout files in `/mnt/lg/cmn_data/manifest` hold an empty
layout while Native Tv Home has the place, which LG's Home reads when it
starts 5 s into boot and draws as a black screen. A home.json without the key
takes it as chosen where an earlier build left that layout. The files
there before, LG's or the LG launcher layout feature's, are kept in
`/var/lib/cleantv/home-takeover-lg-layout` and put back, with LG's Home's
checkpoints deleted so it starts fresh on them, before LG's Home gets its
place back by any route or the option is switched off; the webOS 9 home screen module
refuses to change the layout while the empty one is in place. With the option
off, a layout that cannot be put back stays kept aside and the place is still
taken. The Home key itself is answered
earlier still, by the remote key filter (`remote_keys_reconciler`), which the
compositor loads from configd before any startup hook: while
`nativetv.remoteKeys` carries `starting`, a Home press is kept from LG's
filters, press and release, and the filter asks sam for LG's Home's manifest;
until sam runs Native Tv Home under the id (`main` `nativetv-home`) it shows
`starting` as a toast, and once it does, it opens
Home and leaves later presses to LG's filters for the rest of the boot. A
`genericTimer` set in the filter's `init()` ends the hold 90 s after the filter
loads, so a TV where Native Tv no longer runs, with `starting` left in
configd, still reaches LG's Home; the compositor's clock cannot be used, as it
jumps from 2023 when the TV sets it.
Every release clears `starting`, including both SSH recovery commands, so a
first Home press after recovery reaches LG's filters too. A failed configd
write is retried even where the local map already has the requested value.

The ways back to LG's Home (its tile, holding Home, read from `/dev/input` by
the remote-button worker, and the native client failing, below) unmount and open LG's Home;
the last does not come back by itself. The next app in front, or a
short press of Home on LG's Home, mounts it again. The app in front comes from
the live state's `application` group, which Native Tv Home starts itself
while it is on, as the MQTT bridge starts the groups only with a broker. Native Tv Home, being
LG's Home's app, cannot open LG's Home itself, so the server does, when it has failed.
`cleantvctl stop`, and the watchdog after a third restart in ten minutes, run
`cleantv-daemon --release-home`, which unmounts without switching Native Tv
Home off, so the server takes the place again when it runs.
A failed layout restore retains its backup and reports failure for a later retry.

**The client has to hold Home.** Nothing takes LG's Home's place for a client that cannot run, and LG's Home
comes back for one that cannot stay up.

- *One client.* The Native Tv tile (LG's launcher, the Homebrew Channel's tile) opens the same client as an app of
  its own, `io.github.leonardpitzu.cleantv.dashboard`. Native Tv Home does not need that app: it is staged from the payload, whether the
  tile is on the home screen or not. While Native Tv Home holds the place, the orchestrator closes the tile's client
  (`closeByAppId`) whenever Native Tv Home comes to the front, so the TV keeps one client running, Home's (sam refuses
  the close of an app that is not running, "no valid life handler"); Home's own Native Tv card opens
  Settings in Home's client (`catalogueRow`, below). `com.tvweb.native`, the developer client earlier builds staged, is
  deleted at start.
- *The probe.* `cleantv-tv --probe` (platform/probe.hpp) opens the client's window and context, draws one frame and reads a
  pixel back. `home_probe_gate` runs `assets/dashboard-app/cleantv-tv`, the copy Home is staged from, as sam runs Home: as
  root, without the jailer, with `XDG_RUNTIME_DIR=/tmp/xdg` and no `APPID`, so its window is never shown (exit 0 on the C6,
  webOS 11.2.0). It has a 15 s limit, and exit 10 and 11 are tried again (the display may still be coming up). The
  orchestrator's `supported` is the webOS version and the probe; the switch-on route probes afresh, the server's start and the boot hook's `--takeover-home` use a
  kept verdict. A refusal at the switch-on is an error with the reason; at start it gives LG's Home the place
  and leaves Home switched on (`nativeHome.cause` is `client`), where a webOS version that is not offered still switches
  Home off. `/var/lib/cleantv/native-probe.json` keeps ok, 12 and 13 for the client file's size and time and the firmware.
- *The watch.* The daemon cannot see the process, so the foreground app tells it. Native Tv Home leaves the front for an input,
  which sam puts in front when the app in front is gone, and sam's running list read at once no longer has it: an exit. An input
  chosen from Home leaves Home listed. An app opened from Home also takes it out of the front, and sam may close Home behind it
  (seen once, as YouTube started); that is not counted. The live state drops an empty foreground app, so a front with nothing in
  it is never seen, and a client that dies before its window is shown, or that sam starts again in its own place, changes no
  foreground app and is not counted: the probe is what keeps a client that cannot draw out. Standby, a screen that is off, LG's
  Home opened on purpose and a takeover that is not in place are not watched. `home_crash_breaker` gives LG's Home back at the third exit within two minutes, as `cleantvctl stop` does
  (`--release-home`: home.json is left as it is), clears the Home key's starting notice and puts LG's auto launch back. The
  escape's return and the wake open find it halted; the server's restart, or switching Home on or off, starts it over.
- *The registration.* sam can only send a running native app its `relaunch` over the connection the app opens with
  `registerNativeApp`; LG's SDL does it when `SDL_HINT_WEBOS_REGISTER_APP` is set, which the client does in `main.cpp`
  before `SDL_Init`, but only for the client sam starts: a bounded run (`--duration-ms`, `--time`: the E2E cases and
  `scripts/tv-screenshot.sh`) is started by hand under the jailer, and sam keeps the registration of such a run after it
  exits, so the next launch of the app found a client that was gone and started none. Without the registration a launch of
  the running client changed nothing: the web page earlier releases put in LG's Home's place stayed in front, and the log
  showed the launch at 0, 15 and 30 s with no window change.
- *The preload manager.* On webOS 10 and later it launches `com.webos.app.home` now and then, which with Native Tv Home under
  that id brings it in front of the app being watched (upstream Glasshouse measured three launches in 90 s during a 4K
  stream on a B4, webOS 10.3.2; we have not seen it). While Native Tv Home has the place,
  `HomeTakeoverLifecycleManager::holdLgHomePreload` tells the preload manager not to keep LG's Home loaded
  (`setPreloadPolicy`, `isEnabled` false), after a takeover that worked, and lets it again (`isEnabled` true) after a release
  that sam took, unless the process has already been told so since its last hold (a hold made by the boot hook's process is not
  known, so a process's first release always sends it). After the unmount a release has sam read the manifest again unless
  `getAppInfo` shows LG's (no answer counts as not), since sam keeps Native Tv Home's and would start a script that is gone; when
  sam still does not show LG's after the reread, the release fails and keeps the hold, and sent again it finds nothing mounted,
  rereads and lets LG's Home back. The policy is the preload manager's own and is lost
  when it restarts, so the orchestrator (where the lifecycle manager says the TV needs it) sends it again each minute and when
  the screen comes on, while Native Tv Home is mounted and LG's Home is not open on purpose, under the same lock as the switch. A cold
  start where the preload manager starts after the server can see LG's Home preloaded once, until the next minute. A TV that
  refuses it (a C5, webOS 11.2.0, did every time upstream) is asked each minute and the log says so once.
- *The Home key.* It reaches LG's filters and opens `com.webos.app.home`, Native Tv Home: a relaunch of the running client, or
  a cold start, with Home on screen about 0.5 s after the press. Home's recent apps leave out the tile's app, as they do the other
  apps that are Home itself. Its tile in the apps rows is the client itself, so `catalogueRow` (domain/home.cpp) makes OK on it the client's `dashboard` route, Settings, instead of an `/api/home/open` launch: sam would be asked for the app already in front and nothing would change.

Earlier builds made a separate app, `com.tvweb.home`, the TV's Home
through `defaultApps.home`, the start-up app settings and the remote key
filter. At start, `cleanLegacy` puts back each of those that still names it
(the start-up app as the old snapshot had it, or Live TV), clears the key
filter's Home, and removes the app once nothing has it open. The old app's
appinfo keeps it running in the background after it is left, so its page is
closed through WebAppMgr's `killApp` first; removal still waits until sam no
longer lists it as running.
The snapshot and old app are kept until settings and key restoration succeed;
snapshot values for an earlier Home or idle app are restored too. Switching
off repeats this cleanup, including from the SSH recovery command.

The layout lives in `home.json`, set by the dashboards' Home sections, and is re-read when the file changes, so `cleantvctl
restore-nativetv-home` over SSH is seen by a running server.

Profiles keep one layout each. The layout at the top of `home.json` is the one of the profile in use (`profile`), so
everything that reads or saves the layout is unchanged; `profiles` holds each profile's `id`, `name`, `color` and, for those not
in use, its `layout`. `/api/home/profile` takes `{ action: 'switch', id }`, `{ action: 'add', name?, color?, switch? }`,
`{ action: 'rename', id, name?, color? }` or `{ action: 'remove', id }`; a switch puts the layout in use back in its profile and
takes the other's, and the view's next heartbeat brings the new `layoutVersion`. A file without `profiles` has the one profile,
`main`, which is listed in the status and catalogue but not stored until a second is added. A profile holds only the layout's
keys, so profiles cannot nest; there are at most five, with names of up to 20 characters and colours from the kit's six.
`/api/home` and `/api/home/catalogue` carry `profiles` and `profile`.

The apps are always grouped by kind (the layout has no `sort`: a document or a body that still carries one is read without
it, and nothing is recorded of what was opened last). The grouping uses a table in `service/app_kinds.cpp`: an app's id, then its title keyed as the icon
pack keys titles, then LG's own id prefixes, else `other`. The catalogue gives
each app its `kind` and lists `kinds` (key and label) in the layout's `kinds`
order, which `/api/home/layout` saves after dropping unknown keys and appending
missing ones; the TV client builds one row per non-empty kind from them, and a
long press on a row of the Apps screen moves it, posting the new `kinds`.

A long press on an app of Home's apps row, or of the Apps page when it has one kind, opens the app's menu. Each change from it is
one `/api/home/layout` request: Move sends `order.app` when the app is put down (`orderAfterMove` in `domain/home.cpp`, which
leaves the hidden apps where they were), and Hide sends the whole `hidden.app` (Home's row) or `hidden.appsTab` (the Apps page)
list with the app added. While an earlier request is unanswered a hide is refused with a message, since `execute` drops a
write while one is pending. The two lists are independent:
`home_profiles.cpp` keeps `hidden.appsTab` next to `hidden.app`, seeds it from `hidden.app` the first time a layout without it is
normalised (so what was hidden, LG's promotions included, stays hidden on the Apps page), and gives a reset and a new profile the
same defaults in both. The client's `catalogueRow` leaves out the list that applies (`hiddenIds`: `app`, `dev`, `ch` or
`appsTab`; a catalogue with no `appsTab` falls back to `app`, as the seed does). `appsRow(…, withHidden, list)` lists the hidden
apps of that list, flagged, last: the Apps page's kind card shows them, and the app menu offers Hidden apps when there are any,
Home's row with `app` and the Apps page with `appsTab`. The order
is shared by both. An app hidden under Hide home screen system apps is dropped from the catalogue itself
(`homeCatalogueApps` skips launch points that are not visible), so it is on neither list's page whatever the lists say. The client
applies the saved values to its copy of the catalogue at once, and the next read replaces them.

The client reads OK and Back by the rule webOS uses for the Home button's long press ([remote keys](#remote-control-keys-and-the-home-launcher-across-webos-versions)): both act when
released, unless held for 650 ms, when OK calls `Application::longPress` (an app's menu or lifting a kind's row) and Back
calls `Application::longBack` (the recent apps) once and the release is swallowed. Key repeats are ignored for both. A tap of
Back never opens the recent apps: on Home it goes to the first tab, up to the first row and the bar and stops there
(`Application::back`). Scripts run by the end-to-end cases hold the keys with `{"longPress": true}` and `{"longBack": true}`.

Holding Back on the view opens its Recent apps panel. LG's own is a view inside LG's
Home with no way in from outside, so `home_recent_apps` reads the same
list, `com.webos.service.recent/listRecents`. Removing a card stops its app on
webOS 9.2 but not on webOS 10.3, so Native Tv first stops the selected apps:
`closeByAppId` for native apps, WebAppMgr's `killApp` for web apps. It checks
that they have left `running` before removing their cards with `removeRecent`;
a refused or unconfirmed stop keeps the cards for retry. Close all acts only
on the offered list, leaving Home and any newer cards alone
([TV-RESEARCH](tv-research.md#lg-homes-recent-apps-g3-webos-922)).
A card shows the app's snapshot, or its splash where the TV has none since it
restarted. Pictures are served only from the paths the last list named, and an
app is opened or closed only while it is on the list. Snapshot responses use
`private, no-store` caching. Back cancels a pending panel load; returning Home
discards replies from the previous visit. OK acts once on release.

## Apps kept ready in the background

webOS's preload manager keeps apps loaded so they open quickly, including ones
never opened. On an OLED65CXPUA (webOS 5.6) YouTube, Prime Video, Netflix, Vudu
and the browser held about 660 MB, and an app closed was loaded again in about
15 seconds (#624).

Its list is configd's `com.webos.service.preloadmanager.supportAppList`, one
entry per app with `isEnabled`, read when the preload manager starts. A B8
(webOS 4.4) has 9 entries and a C2 (webOS 9.2) 21, most of them LG's own apps;
several name apps that are not installed. `preload` offers the installed
ones LG preloads, leaving out Home, Live TV, the guide, the HDMI inputs, screen
sharing, AirPlay, voice search and the web app container.

Switching one off writes the list back through `setConfigs` with that entry's
`isEnabled` false, which outlives reboots and app launches, and calls the
preload manager's `setPreloadPolicy`, which takes effect at once but is lost
when it restarts. The preload manager is not restarted, and nothing is closed:
an app already loaded stays until it is next closed or the TV restarts (B8).
configd keeps a written list as a user-defined value with no call to remove it,
so the list is written only once something is switched off. Each app's own
setting from before the first change is kept in `/var/lib/cleantv/preload.json`
for switching it back, and at start the apps switched off are put back off if
the list has lost them, as after a firmware update.

On an OLED48C5PUA (webOS 10.3) the stored list alone does not hold. Each time
the TV is switched on from standby the preload manager reports every app as
`isEnabled` true again, while configd still returns false for the apps switched
off, and 4 seconds later it loaded YouTube. A `setPreloadPolicy` sent while the
TV is on lasts through standby and is gone at the next switch-on. So the server
sends `setPreloadPolicy` again for each app switched off, at its start and at
every switch-on. Sent within a second of the TV reporting Active, it left
YouTube unloaded.

After a cold start the preload manager starts with boot-done (`/tmp/boot-done`;
72.7 s in on a B3, webOS 10.3.2) and loaded LG Channels, switched off, 12 s
later. A fixed 60 s after the server's start missed that once the server started
at about 40 s, so the server sends it 3 s after `/tmp/boot-done` appears, or at
most 3 minutes after its start where there is no such file.

`/var/preferences/webos-preload-manager-conf.json` is not used: the preload
manager writes an app back into it about 3 seconds after the app comes to the
foreground, and preloads it regardless when the file is read-only.

---

## Background Services & Debloating Safety

The debloating engine (`background_services`, kept by `services_keeper`) switches background system daemons off by binding a stub that exits at once over each one's program, and through Upstart controls on older TVs. The programs are a unit's `ExecStart` paths, `/usr/sbin/<bin>` and the catalog's `exe`; a JavaScript one gets `process.exit(0);`, a jailed one (`jail`, the jailer type) is also stubbed in its jail, whose `/usr` is its own overlay. A stub needs no `systemctl daemon-reload`, which a mask under `/run/systemd/transient` does: in a cold start one took 37 s and ran past boot-done, where a reload restarts WebAppMgr (via `lsm-ready.service`). The boot hook binds every stub first and then stops all units in one `systemctl stop`; the early start (`assets/early-service`) runs it at about 21 s, before most of these services start. Any background unit considered for inclusion in `CATALOG` must be verified against webOS boot-time dependency graphs and ActivityManager definitions.

### Forbidden Service: `tvdataexchanger` (Hotel / USB Channel Cloning)

`tvdataexchanger` (`tvdataexchanger.service`) must **never** be added to the debloat catalog or disabled on webOS.

* **Symptom When Disabled**: The TV powers on, UI and audio function normally, but the display video plane remains completely black and muted (`sink: MAIN, muted: true, connected: false`) when launching media apps (YouTube, Netflix, HDMI).
* **Root Cause**:
  1. `/etc/palm/activities/com.webos.service.tvdataexchanger/activity-com.webos.service.tvdataexchanger.json` statically registers an activity with `"foreground": true` and `"continuous": true` that triggers on `luna://com.webos.service.tvpower/power/getPowerState` during `"Prepare Power On"` and `"Prepare Resume"`.
  2. Because the activity is marked `foreground: true`, ActivityManager treats this as an essential foreground transition barrier.
  3. When `tvdataexchanger.service` is masked by systemd, the Luna callback (`luna://com.webos.service.tvdataexchanger/startPowerOnDefault`) fails or hangs.
  4. On webOS 9 and later (e.g. LG G4), this failure stalls the power-on handoff to `com.webos.applicationManager`.
  5. As a result, `videooutputd` never receives a matching `vssForegroundAppId` from `getForegroundApps`. In `videooutputd`, the `MAIN` sink starts muted at boot and only unmutes when the connecting app matches `vssForegroundAppId`. With the foreground state stalled at `unknown`, `videooutputd` holds `muted: true` indefinitely.
* **Why Disabling Offers No Benefit**: On consumer/retail TVs where Hotel Mode is disabled (`enableHotelMode == 0`), `tvdataexchanger`'s power-on handlers (`CHotel::loadAvSettings()` and `CHotel::runAspectRatio()`) abort immediately. It does not touch AV settings or display configurations on consumer sets, uses negligible RAM (~1.8 MB), and consumes 0% CPU after boot.

### Forbidden Service: `alwaysready` (Always Ready Ambient Mode)

`alwaysready` (`alwaysready.service`) was on the list until 0.73.2 and is now retired the same way.

* **Symptom When Disabled**: On an OLED65C4PUA (webOS 10.3.1, firmware 33.31.68), the native Plex app showed video stretched vertically. Switching the service back on and rebooting restored the aspect ratio (#374).
* **Why Disabling Offers No Benefit**: It saves about 3 MB of RAM. The Always Ready screen itself is switched off with the **Always Ready** setting under **Advanced &rarr; Power** (`lifeOnScreenMode`), which leaves the daemon in place.
* **Migration**: at start the services keeper drops both retired IDs from `disabled_services.json`, removes their masks under `/run/systemd/transient`, starts them and rewrites the boot hook. The reported Plex fault cleared only after a reboot with the service running.
---

## Screensaver Staging & Boot Persistence

The one- and two-minute idle timers run on the daemon's event loop. Remote key presses, app changes and audio changes restart the countdown. At expiry the timer checks that the live power, app and playback state still allow the TV's `turnOnScreenSaver` request. This leaves LG's `option.screenSaverTimer` at a firmware-supported value.

Custom QML screensavers are staged in `/var/lib/cleantv/screensaver` and bind-mounted over `/usr/palm/applications/com.webos.app.screensaver`.

* **Cold Boot vs Quick Start+**: On Quick Start+ suspend-to-RAM, active bind-mounts persist in memory. On a cold boot (such as after the 4-hour OLED Pixel Cleaning cycle or extended standby on webOS 9 and 10), `/var/lib/webosbrew/init.d/50-cleantv` re-applies the bind-mount if `/var/lib/cleantv/screensaver/.cleantv-screensaver` is present.
* **Making sam read the new manifest**: sam reads an `appinfo.json` only when it scans, and where LG's screen saver is Flutter (webOS 10 and later) ours changes the app's `type`, so sam has to read it again or the launch goes to the wrong runner. `ScreensaverControl` (`screensaver_control`) and the boot hook try two things in turn: `applicationManager/blockSystemApp` followed by `releaseBlockSystemApp` for the one app (`SamRescanManager::rereadApp`; the block adds `"forceBlockSystemApp": false` where the TV's `applicationManager.blockSystemApp.schema` names it, as webOS 11.2 requires; on a C5 on webOS 10.3.1 sam reported the new type within the second and kept its pid), then the configd nudge below (webOS 9); nothing is blocked where sam has no release, so a TV with only the block goes to the nudge. They never restart sam, the restart behind the black-picture reports in #366, which they used to fall back to. A switch to one of ours that sam has not taken is undone (unmounted, staged files cleared) and answered with an error, and a switch back to LG's is answered as taking effect from the next restart; the boot hook unmounts ours likewise. A running screen saver is relaunched after either, since neither stops it. The release goes out even when the block got no answer, which may still have been a block sam made, and on a TV whose stock screen saver is not QML the boot hook releases it once at every boot, so a run cut short between the two calls cannot leave it blocked. Custom screen savers are on by default on webOS 10 and 11 (#768) and stay held back on webOS 12 and later unless `allowExperimentalScreensavers` is set; the version is read from `/etc/issue`.
* **Reverting to Stock**: When the user selects "LG default" (`stock`), `ScreensaverManager::restoreStock()` unmounts the live overlay and deletes `.cleantv-screensaver` along with all staged files. Without this cleanup, the boot hook would see the stale marker file on cold boot and re-mount the previously staged screensaver. `ScreensaverManager::reconcileStartup()` also clears any orphaned staged files at start if the live screensaver is stock.

---

## PicCap

The server asks PicCap's service only where `/media/developer/apps/usr/palm/applications/org.webosbrew.piccap` exists and webOS is version 3 or later, so a TV without it or running webOS 2 starts no `luna-send` for it (querying PicCap's native service on webOS 2 stalled the Luna bus and tripped a watchdog reboot, #746). For Home Assistant it polls every `piccap.pollIntervalMs` milliseconds (30 seconds by default) while MQTT is connected and the `piccap` entity is not switched off in the entity settings. An old `"piccap": {"enabled": false}` is turned into exactly that at start-up, and the key removed. Telemetry includes boolean `piccap.power` while PicCap answers; the bridge publishes retained `ON` or `OFF` to `<prefix>/state/piccap/power`, and `<prefix>/command/piccap/power` accepts `ON` or `OFF` when `allowControl` is enabled. Discovery carries the `piccap` switch only while a status check has answered, and is republished when that changes. `/api/stats` adds `piccapCapture: {running}` where PicCap answers, for the Advanced tab's switch, which sends the `piccap` control.

No Home wallpapers are packaged; the background is black until one is uploaded. The browser prepares personal JPEG/PNG/WebP images as JPEGs within 1920 × 1080 pixels, the `resolution` the Home app declares, which webOS web apps are drawn at. `/api/home/wallpapers/upload?slot=morning|afternoon|evening|night` accepts only `image/jpeg` with a declared size up to 5 MiB, under the usual authentication, control and Origin guards. One upload is buffered at a time, with a 30-second body deadline, frame/scan structure and dimension checks, a disk-space check and atomic replacement. The server does not decode JPEG pixels. The Apps tab hides a system app by setting `visible: false` in its appinfo, and the TV's launch points, which the Apps row is built from, have no tile for such an app (AirPlay's appinfo has it from LG), so it is hidden on both Homes. On a G3 no launch point carries a `visible` field; the Apps row skips any that says `false` all the same. `home-wallpaper-uploads/<slot>.jpg`, outside the deploy bundle, is that slot's image. File revisions invalidate the browser and TV image URLs after replacement. Uploads are excluded from layout backups.

A failed Home restore persists `restorePending` with the guard stopped; both dashboards keep a retry action until all settings and the Home key are restored. HBC uninstall uses the same owner before removing the app, and skips Home service writes on TVs that never used it. App absence requires the specific `Invalid appId` response, including raw replies accompanying a non-zero luna-send exit. A failed Home layout restore makes the backup result report partial failure.

## Home content views

`GET /api/home/discover` adds `titlesEnabled`, independent of a YouTube-only
feed. Its rows are the three TMDB trending lists of the week (`trending/all/week`,
`trending/movie/week`, `trending/tv/week`) and, with Netflix links on, a
`netflix` row: the titles of those lists that have a Netflix link, in their
order, at most 16, asked once each (the lookup is the one details uses, and is
kept for then).

`GET /api/home/details?type=movie|tv&id=…` and
`GET /api/home/search?q=…` are answered by `HomeContent`
(`native-tv/src/service/home_content.cpp`), which fetches over libcurl; details append
`credits,videos,similar,external_ids`. TV runtime uses episode runtime.
YouTube trailers require an eleven-character video ID. Queries are 2–80
characters; IDs and types are validated before transport.

`home-content.json` stores up to 40 trimmed replies under hashed request
keys, atomically written with mode 0600. Details live for a day and search
for fifteen minutes. Concurrent duplicates share a request, with two active
metadata calls and at most sixteen queued. Failed refreshes use saved replies
when present and wait ten minutes before retrying. No-key requests do not
read this cache or start transport.

With `netflixDeepLinks: true`, `GET /api/home/netflix?type=movie|tv&id=…`
reads the title's TMDB `external_ids.wikidata_id`, then Wikidata entity JSON
for `P1874`. Valid, unambiguous IDs and empty mappings share the cache for
seven days. `POST /api/home/open` with `kind: 'netflix'`, type and TMDB ID
checks the installed app, resolves the mapping on the server, and launches
`netflix` with `params.contentTarget` equal to
`m=https://www.netflix.com/title/<id>&source_type=4`. The metadata view loads
this optional mapping after displaying TMDB details, so Wikidata does not
hold up the details page. No general watch-provider lookup is included.
