# Testing and CI

Every pull request is checked on
[GitHub Actions](https://github.com/leonardpitzu/cleantv/actions) before it is
merged. Nothing in CI needs a TV.

## On every pull request

- **Checks** ([checks.yml](https://github.com/leonardpitzu/cleantv/blob/main/.github/workflows/checks.yml#L19-L38)):
  the TV app reaches for no missing element and is ES5, the documented entity
  list and `deploy.sh`'s file list match the code, no released Home Assistant
  entity is gone without a reason (a deliberate removal is listed in
  `scripts/retired-entities.txt`), the shell scripts pass shellcheck, and the
  entity templates resolve against a B8's real stats.
- **Package build** ([checks.yml](https://github.com/leonardpitzu/cleantv/blob/main/.github/workflows/checks.yml#L42-L53)):
  the Homebrew Channel package, on an Arm runner because the webOSbrew SDK has
  no x86_64 Linux build.
- **Homebrew Channel compatibility check** ([checks.yml](https://github.com/leonardpitzu/cleantv/blob/main/.github/workflows/checks.yml#L58-L73)):
  `webosbrew-ipk-verify` on that package, for webOS 4 and later.
- **cleanTV** ([cleantv.yml](https://github.com/leonardpitzu/cleantv/blob/main/.github/workflows/cleantv.yml#L34-L40)),
  when `cleantv/` changes: the host build with the address and
  undefined-behaviour sanitizers and its CTest suite, then the route manifest
  (`check-route-manifest.js`: every route in `cleantv/contract/routes.json`
  answered by the daemon with its guards).
- **Home Assistant** (`home-assistant.yml`), when the MQTT or discovery code
  changes and weekly: every discovery config the server can publish, through
  Home Assistant's own validation.
- **Docs** (`docs.yml`), when `docs/` or `mkdocs.yml` changes: the site
  built in strict mode, so a broken link fails.
- **CivetWeb release** (`civetweb.yml`), weekly: fails when CivetWeb has a
  release newer than the one the submodule is pinned to
  (`scripts/check-civetweb.py`), so that upstream's fixes are taken in
  ([moving the pin](contributing.md#civetweb)).

## The CTest suite

The C++ unit tests cover each module of the daemon. Among them,
`native-update-blocker` runs the firmware update block on a fake root with a
stand-in `luna-send` and scripted `iptables` and `ip` (every layer applied, a
second check changing nothing, the Homebrew Channel's switch turned off,
blackhole routes on a kernel without packet filtering, a download cancelled but
not an install, the settings put back when switched off);
`native-devtools-firewall` covers the DevTools rule, `native-services-keeper`
the background services and `native-mqtt-*` the MQTT client, topics and telemetry against a scripted broker.
`native-luna-bus` runs the Luna client over a stand-in `libluna-service2`
(`cleantv/tests/fake_luna_service.cpp`, loaded through `CLEANTV_LUNA_LIBRARY`):
calls, a subscription, a timeout, and luna-send taking over when the library is
missing, the hub refuses the daemon or a call is refused.

The `native-daemon-runtime-*` cases (`cleantv/tests/daemon_runtime.py`) start
the real daemon on a fixture root with `native-fake-luna-send` as its
`luna-send` (`CLEANTV_FAKE_LUNA_MODE` picks a scenario) and drive it over HTTP
and a stand-in MQTT broker, reading what Home Assistant would see from the
telemetry it publishes. `native-stats-collector` also checks that a TV that is
off is asked only for its power state.
`native-route-probe` asks the daemon for every route in
`cleantv/contract/routes.json` and fails on one it does not serve.
`native-csrf-policy` holds every route that changes something to its
JSON-only rule, and `native-ui-suites` runs `cleantv/tests/ui/`: the TV app's
markup and script agree on element ids and the five tabs, every route the
script calls is in the manifest, and the page loads nothing the build does not
put inline (`cleantv/tools/build_page.py`).

Real captured TV data is in `cleantv/tests/fixtures/tv/`: stats from a B8
(webOS 4), a CX (webOS 5), a G4 and a C4 (webOS 9).

## Running them locally

From the repository root:

```bash
python3 cleantv/build.py --test
python3 cleantv/build.py --sanitize --out cleantv/build-host-ninja-asan --test
node cleantv/tests/contract/check-route-manifest.js
./scripts/check-ui-ids.py
./scripts/check-es5.py
./scripts/check-drift.py
./scripts/check-entity-stability.py
./scripts/check-entities.py --stats cleantv/tests/fixtures/tv/stats-b8-webos4.json
mkdocs build --strict
```

`--test-filter REGEX` limits CTest to matching names and `--target NAME`
builds only that target. `--sanitize` needs its own `--out` directory, since
the compiler flags differ. `build.py` uses `ccache` and Ninja when they are
installed.

The ARM build
([Install from source](../getting-started/install.md#install-from-source))
is needed when daemon code changes.

## Trying a build on a TV

`cleantv/lifecycle/deploy.sh <tv-ip>` installs the ARM build and restarts the
server. A pull request's **Testing** section names the TV, its webOS version,
what was done and seen, and what was not tested.

## Releases

A `v*` tag runs `homebrew-channel.yml`, which builds
`io.github.leonardpitzu.cleantv_<version>_all.ipk` and attaches it, with its
manifest, to a draft release. The tag has to match `cleantv/VERSION`. Once the
draft is published, the Homebrew Channel repository (`docs/api/apps.json`,
whose `manifestUrl` reads the latest release's manifest) offers it as an
update; the repository file itself changes only when the app's id, title or
icon does, which `check-drift.py` holds it to.
