# Architecture

`cleantv/` holds the server that runs on the TV, the TV app it serves (under
`web/`), the lifecycle scripts (under `lifecycle/`) and all tests. The server
is one C++14 daemon with a metrics worker beside it; no Node runs on the TV.
webOS 4 is the oldest firmware it supports.

```mermaid
flowchart TD
    App[TV app in the TV's browser] --> Httpd[cleantv-daemon: CivetWeb on 127.0.0.1]
    Httpd --> Modules[Daemon modules and service libraries]
    Modules --> Luna[luna-send children and subscriptions]
    Modules --> Files[JSON files under /var/lib/cleantv, hosts table, iptables]
    Modules --> Mqtt[MQTT client and Home Assistant discovery]
    Modules --> Worker[cleantv-service: process and system metrics]
    Worker --> Proc[Read-only procfs/sysfs and filesystem counters]
```

## Boundaries

- `core` owns JSON values and small shared helpers.
- `domain` holds the shared raw-TV names (`names`) and the server's English
  messages (`say`). It contains no I/O, threads, clock reads or GPU calls.
- `service` owns the logic the daemon calls and that tests run without a TV:
  procfs/sysfs parsing and the metrics worker, LG settings rows, privacy and
  ad blocking, background services, config settings, PicCap and the syslog
  parser.
- `daemon` owns persistence, scheduling and the HTTP front door.
  - The event loop keeps timers and callbacks on one thread and runs blocking
    work in a bounded pool. Each active Luna subscription holds a pool worker
    until it closes, so the pool is sized for the subscriptions plus regular
    blocking work.
  - The config loader reads the file-only settings and keeps unknown JSON
    fields. `JsonFile` writes private temporary files, syncs file and directory
    metadata, keeps a last-good copy and quarantines invalid state.
  - The child runner starts processes with `posix_spawn`, captures bounded
    output and spaces launches, with urgent calls first. The Luna client uses
    it for bounded one-shot calls and supervised subscriptions with reconnect
    backoff.
  - `StateSubscriptions` owns the live state groups; `StatsCollector` builds
    `/api/stats` from the system snapshot and the TV's services.
  - `http_frontdoor` handles every route. A request is answered only from a
    loopback peer with a loopback `Host`, and a request that changes something
    must be JSON. `contract/routes.json` lists every route with its owner, and
    the checkers hold the front door to it.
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
    workers. The HTTP proxy to a Node upstream is still compiled for the
    daemon's tests and answers 502 when there is no upstream.

`TVWEB_DATA_DIR` relocates the data root; `cleantv-service` takes procfs and
system-root arguments, and the event loop accepts an injected clock, so tests
run the real modules against a fixture root.

## The worker

`cleantv-service` is a disposable metrics worker. Its operations return
process reads and system snapshots through a versioned stdout envelope; its
watchdog operation also reaps a direct child that is stuck before exec.
Matching requests share one child; failures back off per operation for one
minute and a run has a twelve-second limit. The daemon keeps its own CPU
window and network-rate baselines.

## Runtime

The runtime lives under `/var/lib/cleantv/native`. Installs replace binary
inodes, so a running read can finish during an update. `tools/runtime_payload.py`
stages the daemon, the worker and their recursively resolved SDK shared
libraries, collects their licence notices and records SHA-256 hashes; the
daemon and worker search that directory. TV executables embed json-c.

## Decisions

- webOS 4 is the oldest firmware supported.
- The server listens on 127.0.0.1 only and has no password: the TV app is its
  only client, and Home Assistant reaches the TV over MQTT.
- CivetWeb serves HTTP, and libcurl with the SDK's OpenSSL does MQTT TLS.
- The shell watchdog (`cleantvctl`) stays; the daemon writes the heartbeat it
  watches.
- On-disk format changes need explicit versioning, atomic writes and a way
  back.
