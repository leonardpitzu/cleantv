# Architecture

`cleantv/` holds the server that runs on the TV, the TV app it serves (under
`web/`), the lifecycle scripts (under `lifecycle/`) and all tests. The server
is one C++14 daemon; no Node runs on the TV.
webOS 4 is the oldest firmware it supports.

```mermaid
flowchart TD
    App[TV app in the TV's browser] --> Httpd[HTTP front door: CivetWeb on 127.0.0.1]
    HA[Home Assistant] --> Mqtt[MQTT client and Home Assistant discovery]
    Httpd --> Core[TvCore: reads, controls, settings]
    Mqtt --> Core
    Core --> Modules[Daemon modules and service libraries]
    Modules --> Luna[Luna calls: the daemon's own bus connection, else luna-send]
    Modules --> Files[JSON files under /var/lib/cleantv, hosts table in /tmp/cleantv, iptables]
    Modules --> Proc[Read-only procfs/sysfs and filesystem counters]
```

## Code map

Paths are from the repository root.

- `cleantv/src/daemon/main.cpp` - entry point: config, wiring the modules
  together, the state subscriptions, the update blocker's timers and the
  heartbeat.
- `cleantv/src/daemon/mqtt_bridge.cpp` - the MQTT side, over the core: the
  broker connection, live state and telemetry, Home Assistant discovery, the
  remote's buttons as events, and the commands that come in.
- `cleantv/src/daemon/tv_core.cpp` - what the server does for the TV app and
  MQTT alike: the reads, settings, privacy and services changes, and the
  caches in front of LG's services; `control_actions.cpp` has one method per
  control command.
- `cleantv/src/daemon/http_frontdoor.cpp` - every HTTP route and the loopback
  check, over the core; `http_static_assets.cpp` serves the TV app's page,
  built and gzipped by `tools/build_page.py`.
- `cleantv/src/daemon/` otherwise, one concern each: `update_blocker` (the
  firmware update block's layers), `adblock_manager` (the hosts table),
  `services_keeper` (background services held off), `devtools_firewall`,
  `luna`, `luna_bus` and `child_process` (Luna calls and subscriptions, over
  the daemon's own bus connection or luna-send, and the spacing of child
  starts), `state_subscriptions` (live state), `stats_collector`
  (what the telemetry is built from), `mqtt_*` and `ha_*` (the MQTT client,
  topics, Home Assistant discovery and telemetry).
- `cleantv/src/service/` - the logic the daemon calls, testable without a TV:
  `lg_settings`, `privacy_*`, `adblock*`, `background_services`,
  `config_settings`, `system_metrics`.
- `cleantv/src/domain/` - `names` (raw TV values as display strings) and `say`
  (server-side messages); `cleantv/src/core/` - JSON and small shared helpers.
- `cleantv/web/ui.html` and `cleantv/web/ui/app.{css,js}` - the TV app: five
  tabs (Updates, Privacy, Services, Bluetooth, MQTT) on a left rail, driven by the remote.
  `hbc/app/index.html` is the Homebrew Channel app that sets up the server and
  opens it.
- `cleantv/lifecycle/` - `cleantvctl` (start, stop and watchdog on the TV),
  `50-cleantv.sh` (the boot hook), `install-app.sh` and `deploy.sh` (installs
  over SSH; its `FILES` list must name every file the TV needs).
- `hbc/` and `scripts/build-ipk.py` - the Homebrew Channel package.
- `cleantv/tools/runtime_payload.py` stages the runtime and its ABI and hash
  manifest for the SSH and Homebrew packages; `cleantv/contract/routes.json`
  lists every route and its owner.
- `cleantv/tests/` - C++ unit tests, `daemon_runtime.py` (the daemon against a
  stand-in `luna-send`), `contract/` (route manifest, CSRF policy), `ui/` (the
  TV app's script run on the host) and `fixtures/tv/`, real stats from a B8
  (webOS 4), a CX (webOS 5), a G4 and a C4 (webOS 9).

## Boundaries

- `core` owns JSON values and small shared helpers.
- `domain` holds the shared raw-TV names (`names`) and the server's English
  messages (`say`). It contains no I/O, threads, clock reads or GPU calls.
- `service` owns the logic the daemon calls and that tests run without a TV:
  procfs/sysfs parsing, LG settings rows, privacy and ad blocking, background
  services and config settings.
- `daemon` owns persistence, scheduling and the HTTP front door.
  - The event loop keeps timers and callbacks on one thread and runs blocking
    work in a bounded pool. Each Luna subscription that luna-send carries
    holds a pool worker until it closes, so the pool is sized for the
    subscriptions plus regular blocking work.
  - The config loader reads the file-only settings and keeps unknown JSON
    fields. `JsonFile` writes private temporary files, syncs file and directory
    metadata, skips a save that changes nothing and quarantines invalid state.
  - The child runner starts processes with `posix_spawn`, captures bounded
    output and spaces launches, with urgent calls first. The Luna client uses
    it for bounded one-shot calls and supervised subscriptions with reconnect
    backoff.
  - `LunaBus` connects the daemon to the bus itself, through the TV's
    `libluna-service2` loaded at run time, with a glib main loop on a thread
    of its own. The hub lets it on only with the role `cleantvctl` writes.
    Once it is registered, the Luna client sends calls and subscriptions
    without an app id over it, and the rest through luna-send. luna-send also
    takes every call while the library or the role is missing, and any call
    the bus refuses.
  - `StateSubscriptions` owns the live state groups; `StatsCollector` builds
    the snapshot the telemetry is made from; while the TV is off it asks only
    for the power state.
  - `TvCore` does what the TV app and MQTT ask: the reads with their caches,
    the control commands (`ControlActions`), settings, privacy, background
    services and the settings held off at start. The HTTP front door and the
    MQTT bridge are adapters that call it; neither goes through the other.
  - `http_frontdoor` handles every route: it reads the body, calls the core
    and answers. A request is answered only from a loopback peer with a
    loopback `Host`, and a request that changes something must be JSON.
    `contract/routes.json` lists every route with its owner, and the checkers
    hold the front door to it.
  - `UpdateBlocker` applies FW Block's layers at start, every ten minutes and
    when switched, and cancels an update download every 30 seconds.
    `AdBlockManager` owns the hosts table, `ServicesKeeper` re-applies the
    switched-off background services at start and every five minutes, and
    `DevtoolsFirewall` closes WebAppMgr's DevTools port at every start.
  - MQTT: the client (libcurl connect-only TLS), the topic names, Home
    Assistant discovery, the telemetry payload, availability and the command
    router. Config changes republish discovery when the offered entities
    change.
  - `cleantv-daemon` composes these as a resident process with signal-driven
    shutdown; shutdown cancels Luna children before the event loop drains its
    workers. Each module has a `CLEANTV_<NAME>=0` switch (`STATE`, `MQTT`,
    `SERVICES`, `UPDATE_BLOCK`, `LUNA_BUS`) so a
    test can run the daemon without it; all are on by default. A stand-in
    `luna-send` (`CLEANTV_LUNA_SEND`) keeps the bus off too.

`CLEANTV_DATA_DIR` relocates the data root, `--proc-root` and `--system-root`
move procfs and the system files, and the event loop accepts an injected clock, so tests run the real
modules against a fixture root.

## Runtime

The runtime lives under `/var/lib/cleantv/native`. Installs replace binary
inodes, so a running read can finish during an update. `tools/runtime_payload.py`
stages the daemon and its recursively resolved SDK shared libraries, collects
their licence notices and records SHA-256 hashes; the daemon searches that
directory. TV executables embed json-c.

## Decisions

- webOS 4 is the oldest firmware supported.
- The server listens on 127.0.0.1 only and has no password: the TV app is its
  only client, and Home Assistant reaches the TV over MQTT.
- CivetWeb serves HTTP, and libcurl with the SDK's OpenSSL does MQTT TLS.
- The shell watchdog (`cleantvctl`) stays; the daemon writes the heartbeat it
  watches.
- On-disk format changes need explicit versioning, atomic writes and a way
  back.
