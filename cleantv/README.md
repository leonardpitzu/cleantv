# cleanTV server

The server that runs on the TV: `cleantv-daemon`, one C++14 process, and
`cleantv-service`, a worker it calls for process and system metrics. The
daemon listens on 127.0.0.1 only and serves the TV app, which the TV's own
browser shows. [ARCHITECTURE.md](ARCHITECTURE.md) defines the module
boundaries.

## Layout

```
contract/        routes.json: every route, its owner and its guards
lifecycle/       cleantvctl (start, stop, watchdog), the boot hook, install-app.sh and deploy.sh
web/             The TV app: ui.html and ui/app.{css,js}, strict ES5
src/core/        JSON and small shared helpers
src/daemon/      The daemon: HTTP front door, update blocker, ad blocker, services, MQTT, state
src/domain/      Raw TV values as display strings, server-side messages
src/service/     The logic the daemon calls, testable without a TV, and the metrics worker
tests/           Unit tests, the daemon against a stand-in luna-send, contract and UI checks
third_party/     CivetWeb, json-c, the ad blocker's domain lists and SDK runtime notices
tools/           runtime_payload.py, which stages the ARM runtime and its manifest
```

## Build and test

What to install is in
[Contributing](../docs/development/contributing.md#building-and-testing);
`python3 cleantv/build.py --check` lists what is missing.

```sh
python3 cleantv/build.py --test
python3 cleantv/build.py --sanitize --out cleantv/build-host-ninja-asan --test
```

Without `--out`, `build.py` uses `build-host-ninja` when Ninja is installed
and `build-host` otherwise. `ccache` is the compiler launcher when it is
installed (`--no-ccache` turns that off), and `--build-jobs N` sets the
compile parallelism. `--target` builds one target and can be repeated;
`--test-filter` is a CTest regular expression. With both `--target` and
`--test`, a filter is needed so CTest does not start tests that were not
built:

```sh
python3 cleantv/build.py --target cleantv-daemon \
  --test-filter '^native-daemon-runtime-' --test-jobs 8
```

Each `native-daemon-runtime-*` case is registered separately, so they run in
parallel. One case runs alone with:

```sh
python3 cleantv/tests/daemon_runtime.py \
  cleantv/build-host-ninja/cleantv-daemon \
  DaemonRuntimeTests.test_native_last_app_internal_bridge
```

## The daemon

`lifecycle/cleantvctl` and the boot hook start it with `--listen`. It loads
`/var/lib/cleantv/config.json`, starts the event loop and a 20-second
heartbeat, and exits cleanly on SIGTERM. `--assets-root PATH` points it at
another asset folder for host tests; `--restore-adblock` applies the saved hosts
table at boot and exits.

## The worker

`cleantv-service processes [--all]`, `cpu` and `system` print one versioned
JSON reply and exit. `cleantv-service port [--data-root PATH]` prints the
port from `config.json` (8080 when it is missing or invalid), which the
lifecycle scripts read. `cleantv-service reap-stuck-children --pid PID` kills
the daemon's children that are stuck on its executable; the watchdog calls it.

## The TV build

The ARM build uses a relocated
[webOSbrew native SDK](https://github.com/webosbrew/native-toolchain):

```sh
python3 cleantv/build.py --sdk /path/to/arm-webos-linux-gnueabi_sdk-buildroot
python3 scripts/build-ipk.py --native-build cleantv/build-webos
```

It embeds json-c and CivetWeb. `tools/runtime_payload.py` resolves the
non-system ARM libraries from the SDK sysroot, checks ARM ELF and glibc
requirements, and records a SHA-256 manifest; the daemon and worker find them
through `LD_LIBRARY_PATH` under `/var/lib/cleantv/native/`. Where the SDK
omits a library's notice, the pinned notices in
`third_party/sdk-runtime-notices/SOURCE.md` are used.
