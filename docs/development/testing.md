# Testing and CI

Every pull request is checked on [GitHub Actions](https://github.com/ihtisham1211/native-tv/actions) before it is merged. Most of
the checks exist because a mistake of that kind once reached a release, or
could have without anyone noticing: the TV gives little feedback when
something is wrong, and Home Assistant and the TV's own browser fail quietly.

## On every pull request

[`checks.yml`](https://github.com/ihtisham1211/native-tv/blob/main/.github/workflows/checks.yml) runs these on each pull request and each merge to main. [`native-tv.yml`](https://github.com/ihtisham1211/native-tv/blob/main/.github/workflows/native-tv.yml) builds the daemon and its worker for the host with address and undefined-behaviour sanitizers and runs CTest when native sources change.

| Check | What it catches |
| :--- | :--- |
| `check-es5.py` | ES6 syntax, or a call or CSS the TV browser lacks, in the pages the TV shows (`native-tv/assets/google-tv/`). The phone dashboard is not restricted. |
| `check-ui-ids.py` | An element the dashboard's script reaches for that the page no longer has. |
| `check-strings.py` | Dashboard text or a `say::msg` message without a key, one key used for two different texts, and a dictionary in `native-tv/assets/i18n/` that does not parse, holds a key nothing uses, or has placeholders or markup that differ from its English, or a language `i18n.js` lists without a file or a name. Translations made from English that has since changed are reported, not failed. [Strings](strings.md) has the rules. |
| `check-screensavers.py` | Screen saver QML that the TV's QtQuick version cannot load. |
| `check-drift.py` | The [entity reference](../integrations/home-assistant-entities.md) out of step with the entities the daemon publishes, a file missing from `native-tv/lifecycle/deploy.sh`'s list, which would never be installed, and an asset the TV client names (`local:...`, the Google Sans Flex and Roboto fonts) that `tools/runtime_payload.py` does not stage for it. |
| `check-entity-stability.py` | A Home Assistant entity from the last release that has gone, been renamed or changed domain, which leaves it unavailable and stops every automation that used it. A deliberate removal is listed in `scripts/retired-entities.txt` with its reason. |
| `shellcheck` | Mistakes in `deploy.sh`, `cleantvctl` and the boot script in `native-tv/lifecycle/`. |
| `check-entities.py` | A Home Assistant entity reading a field the TV's telemetry does not have, checked against a B8's real telemetry. |
| `check-retired-files.py` | A file the last Node release installed that `deploy.sh` no longer ships and `retired_files.cpp` does not delete at start, which an upgrade would leave on the TV for good. The release's file list is `scripts/last-node-release-files.txt`. |
| `check-route-manifest.js`, `check-test-matrix.js` | A route in `native-tv/contract/routes.json` the daemon does not answer or answers without its guards, and a legacy suite that `native-tv/contract/test-migration.json` does not account for. Run by `native-tv.yml`. |
| CTest: `native-csrf-policy`, the UI suites | A mutating route without its CSRF defences; the dashboard's scripts and the boot hook's launch decision, run on the host (`native-tv/tests/ui/`). |
| Package build | The Homebrew Channel `.ipk` still builds, and passes the Homebrew Channel's own compatibility check for webOS 4 and later. |
| Native tests | Each part of the daemon, and the daemon as a whole against a stand-in `luna-send` and MQTT broker (`native-tv/tests/daemon_runtime.py`), with a TV that answers, one that answers late, wrongly or not at all, MQTT disabled and a Native Tv Home file missing, checking that the dashboard keeps answering and telemetry keeps flowing. |

## Running the suites

From the repository root:

```bash
python3 native-tv/build.py --service-only --test
python3 native-tv/build.py --service-only --test --sanitize --out native-tv/build-host-ninja-asan
```

`--test-filter REGEX` limits CTest to matching names and `--target NAME` builds
only that target, so a change to one module builds and runs only what it
touches. A separate `--out` directory is needed for `--sanitize`, since the
compiler flags differ.

The tests need no TV. `native-tv/tests/daemon_runtime.py` starts the real
daemon on a fixture root with `native-fake-luna-send` as its `luna-send`
(`NATIVETV_FAKE_LUNA_MODE` picks a scenario, `NATIVETV_FAKE_LUNA_DETAILS`
logs each call) and drives it over HTTP. Real captured TV data lives in
`native-tv/tests/fixtures/tv/`: stats from a B8 (webOS 4), a CX (webOS 5), a G4
and a C4 (webOS 9), and receiver and settings dumps. Expected values recorded
from the former Node server are in `native-tv/tests/fixtures/*.json`.

`node native-tv/tests/ui/run.js [filter]` runs the UI suites.
`test-hbc-launch.js` checks that the Homebrew launcher opens the native app, attempts setup once if the app is unavailable and offers a retry after a refusal.

## Native TV checks

[`native-tv.yml`](https://github.com/ihtisham1211/native-tv/blob/main/.github/workflows/native-tv.yml) builds the C++ daemon
with address/undefined-behavior sanitizers and runs CTest when native sources
change. `python3 native-tv/build.py --test` reuses the host build and runs
the unit suites, the daemon runtime suite and the contract checks. Native
tests live under `native-tv/tests/`; they require no running server or TV.
Compilation is measured separately from test runtime.

CTest starts the costliest tests first, so a test that takes minutes is given a
`COST` in `native-tv/CMakeLists.txt`: `native-golden` (188 s under the sanitizers on a
four-core runner, the longest by four times) has one, and starts beside the rest instead
of alone at the end. Without it the 257 tests took 465 s there; scheduling the same
timings with it gives about 340 s, which is the work of the other tests divided by four
plus the two `RUN_SERIAL` tests, which run alone.

The legacy `test/` suites that tested the Node release are gone.
`native-tv/contract/test-migration.json` records, for each of them, the native
test that took it over or the reason it was retired, and `check-test-matrix.js`
keeps that record whole.

`native-tv/tests/contract/node-free-probe.py BUILD/cleantv-daemon` starts the daemon with no upstream
and requests every route in `native-tv/contract/routes.json`. It lists the method/path pairs that still
answer 502, which must stay empty. Routes that outlast the probe's timeout on the fixture bus are listed
separately. `--flags=STATS,INSTALL,...` adds `TVWEB_NATIVE_*` switches; `--fail-on-node` makes a non-empty
list a failure, which `native-probe-node-free` uses. The icon listener (main port plus two, `iconServer`
on) is asked on its own port.

### The TV client

`cleantv-tv` has three options for tests and for the TV.

- `--probe` opens the same window and GLES 2 context as the client, draws one
  frame, reads a pixel back and prints one JSON line. The exit code says why it
  failed: 10 no display, 11 no window or context, 12 shader or GL error or a
  texture limit under 2048, 13 the pixel read back is wrong (codes in
  `src/platform/probe.hpp`). The install gates the native Home on 0.
- `--time=<ms>` runs on a fixed clock (frame N at N x 1000/60 ms) and stops at
  that time, capturing a PPM with `--capture`. Two runs of the same script give
  identical files. Between frames the loop waits for the replies and pictures the
  last frame asked for, so a screen that reads the daemon (Home, against
  `tests/home_fixture.py`) is drawn the same on every run.
- `--perf=<file>` writes one JSON line per frame (interval, build and submit
  ms, draws, vertices, texture MB, and `inputMs` when the frame shows an input
  event: the time from the event's timestamp to the swap call returning, not
  to the display) and a final summary record, and prints
  `perf: frames=... p50=... p95=... p99=... late=...` at exit. `late` counts
  intervals over 33 ms (over 50 ms in the 30 fps ambient mode). No overlay is
  drawn. The `swap` field is the loop's pace, 1 or 2 (ambient); the swap
  interval itself stays 1, because changing it cost the first frame after
  the change two display periods.
- `--report=<file>` writes a JSON summary at exit: renderer, GL version, frame
  count, texture bytes, the screens shown, checkpoints, and `startup`, the
  milliseconds from the start of `main` to the window, the renderer, the atlases,
  the prewarm and the first swap.
- `NATIVETV_DEBUG_SKIP=a,b,...` (environment, read once) leaves one kind of
  drawing out, to find what a frame's time goes on: `shadows`, `rings`,
  `images`, `text`, `icons`, `gradients`, `fills`, and `wallimg`, `wallgrad`,
  `wallfill` (or `wall`) for the same kinds when they cover most of the screen.
  Other switches change how it draws: `nocore` draws every shape whole on the
  distance field, `flat` drops the field from the shaders, `noblend`, `half` and
  `quarter` (a smaller viewport of the same swap), `finish` (a `glFinish` after
  the draws, so the perf log's `submitMs` is GPU time) and `trace` (prints the
  phases of any submit over 8 ms).
  `NATIVETV_DEBUG_BENCH=<ms>` draws the frame on screen at that time again and
  again under each of those switches, then synthetic full-screen layers and a chain
  of draws, and prints the milliseconds per frame to stderr; the screen script puts
  the client in the state to measure.

`tests/perf_bench.py` is not a CI test: it runs the client through fixed
scenarios (idle, rapid navigation, the Quick drawer, the Apps row) against the
Home fixture and prints frame times, input-to-swap time, CPU, memory and
context switches as medians over several runs, for comparing two builds on one
machine ([the benchmarks](performance-benchmarks.md)).

`native-client-platform` (`tests/client_platform.py`) runs the binary for the
probe exit codes, capture determinism, the perf log, the 30 fps ambient pacing
and SIGTERM. `native-frame-loop` covers the statistics and the clock.
`tests/golden/golden.py check` renders the screens in `tests/golden/cases.json`
with `--time` and compares each with its PNG, per pixel with a tolerance,
writing `<name>.actual.png` and `<name>.diff.png` when one fails;
`golden.py update` rewrites the PNGs after an intended change. The `oled-*` cases
repeat Home, Apps by kind and Settings with `--theme n-oled-care`, and the `apple-*` cases
repeat Home, the dock risen to the grid, the bar brought in over its pill, the top picks, Apps
by kind, Settings, Live, Quick settings, Details, the profiles and the TV theme picker with
`--theme n-apple-tv`; every other case
is `n-google-tv`, so a theme change that touches it shows as a changed golden. A case may name
`"fixture": "home"`, which serves the stand-in daemon in `tests/home_fixture.py`
(an invented catalogue, feed and generated artwork), and a `"script"` of timed
keys; the Home and Apps cases catch the page at rest, mid-entrance, with the
pill stretched, after a row snap and with the recent apps open. The Quick drawer
(mid-slide, at rest, a list of choices, the switches), Profiles (`"profiles": 3`
gives the fixture three profiles), the profile editor, title details with and
without the overview sheet and the search with results each have a case; the
fixture also answers stats, details and search. It can also run alone
(`home_fixture.py [--art DIR]`) to point a hand-run client at it.
`"fixture": "dashboard"` serves `tests/dashboard_fixture.py` instead: a real C4's
stats (`tests/fixtures/tv/stats-c4-webos9.json`), the ten dashboard sections' replies
and the Homebrew catalogue with a small install state machine, all from
`tests/fixtures/tv/dashboard/`. The Live, Settings and Catalog cases use it
(`live-*`, `settings-*`, `catalog-*`; `settings-subsections` and `settings-follows` show the
subsection pills and the page following the list), and it also runs alone for a hand-run client;
`NATIVETV_FIXTURE_DELAY_MS` makes its sections answer late, to see the loading indicator with
`--duration-ms` (a `--time` run waits for each reply before it draws).
The Setup cases use
`"fixture": "setup"` (the first-run routes of `tests/setup_fixture.py` over a wiped data root, so the client opens setup) or `"setup-settled"` (a TV that has done it, so `--screen setup:handoff` stays put); the fixture can run alone
(`setup_fixture.py ROOT [--no-standby] [--demo]`). `setup-pin` and `setup-pin-own` are the admin PIN
step's two choices and its digit pad; `pin-prompt` is the PIN screen (`--screen pin`, two digits typed) over the
settled fixture. The tolerance
absorbs the anti-aliasing difference between GPUs (a Mac and Mesa's llvmpipe),
so a case that must match exactly on one machine sets `tolerance` and `maxBad`
itself. The tests that need a GL context skip where there is none (a CI runner
without Mesa); `NATIVETV_REQUIRE_GL=1` makes that a failure. On Linux without a
display they use SDL's `offscreen` driver, which needs Mesa's EGL
(`libegl1`, `libgl1-mesa-dri`).

`native-dashboard` (`tests/dashboard_screens.cpp`) covers Live, Settings and
Catalog. Its model checks snapshot what the screens would show of the real stats of
four TVs (`tests/fixtures/tv/stats-*.json`) and of every dashboard section's
rows (text files in `tests/fixtures/tv/dashboard/snapshots/`; change one on
purpose and rewrite them with `NATIVETV_UPDATE_SNAPSHOTS=1`). Its screen checks
drive the application over a fake `Services`: focus paths, the writes OK issues and
the routes they use, the second OK a risky change waits for, an install from the
catalog to its result (an install the server refuses for want of the admin PIN opens the PIN screen over the catalog, and an unlock returns to it), and what each screen does when a read fails. Settings' two
panes are checked key by key (Right and OK into the page, Left and Back out, Left
and Right never changing the section, the subsection pills and the one a section
reopens on). Every write kind (a switch, a stepper, a confirmed action, the network
switch, the screen saver's delayed start, the catalog's uninstall and install) is
checked for the visible state changing in the next frame with no reply, and for a
refusal putting it back with a message. A refresh while the focus is on the last
row, also among rows with the same title, must keep the focus, the subsection and
the scroll. `native-kit` also checks that the loading indicator stays under forty
nodes and turns.

`native-overlay-screens` (`tests/overlay_screens.cpp`) drives the Quick drawer,
Profiles, title details and the search and profile editors the same way: focus
paths, the requests each makes and the replies it takes (a refused write is taken
back and says why, a reply to an older request is dropped), the profile avatars and
their names, a rename shown at once and put back when refused, the eight-deep stack
of related titles, and Back returning to Home as it was. It shares its fake `Services`
and clock with `native-quick-drawer` in `tests/overlay_harness.hpp`.

`native-quick-drawer` (`tests/quick_drawer.cpp`) drives the Quick drawer through the
application: the first opening shows turning circles where nothing has been read, the
next opening shows last time's values before any reply and reads behind them, a held
volume or light key (5 to 95 and 95 to 5, replies late and out of order, stale reads
between) shows every value at once and never moves it against the key, the TV's cap wins
after the one read-back, a refusal or silence puts the value back with a message (also
after the drawer has gone), the choices (picture, sound, sleep) and the Home switches
show at once with the newest winning, and Back, a click beside the drawer and a route to
Home all leave it. `tests/home_fixture.py` keeps what `/api/control` is told, so a read
after a write says what was written.

`native-navigation-walk` (`tests/navigation_walk.cpp`) walks the remote through every screen with
seeded random keys, OK held, Back held, pointer clicks on the scene's hits, catalogue changes under the
page and replies that come late, out of order, fail or never come (300 seeds of 80 steps; `NAVWALK_SEED=n`
replays one seed with its whole trail, `NAVWALK_SEEDS` and `NAVWALK_STEPS` widen a search). After every
step the screen is a known one, every focus index is inside what exists, and at rest the focused thing has
a hit on the canvas. From any state a few taps of Back reach the first Home tab without passing through
the recent apps, and a tap of Back on the top bar changes nothing; Back from a drawer, Search, Profiles
or Details gives Home back with the focus where it was; a key on a dimmed screen only wakes it. A failure
prints the seed, the step and the trail; `kKnown` in the file lists failures that wait for a fix.

`native-optimistic` (`tests/optimistic.cpp`) holds the optimistic-update layer every page
writes through (`ui/optimistic.hpp`) to its rules, over a fake `Services` whose replies the test
holds back, reorders and refuses and a clock the test moves: a changed value shows at once with
no reply at all, a held key (5 to 95 and 95 to 5, many writes, replies out of order, stale
reads in between) never moves the shown value backwards, writes leave at most every 120 ms
and the last always goes, a refusal and eight seconds of silence put the value back with a
message, a read during a pending write does not overwrite it and the one read-back afterwards
decides, volume steps are sent as a net sum one at a time, batches and dependent rows follow
what is shown. `native-optimistic-guard` (`tests/optimistic_guard.py`) fails when a page in
`src/ui` calls the raw `services().write` instead of `host.optimistic()`; the pages that
still do are listed in `tests/optimistic_guard.json`, and the counts only go down.

`native-theme-screen` (`tests/theme_screen.cpp`) drives the TV theme picker as the remote does: a choice shows at once and is saved through `/api/control`, the Keep sheet (kept, refused with Back, timed out after ten seconds), a save the server refuses, the client following the theme the server names in caps and the catalogue, and the one-time offer of OLED Care. `native-oled-budget` (`tests/golden/oled_budget.py`, no GL) reads the `oled-*` goldens and fails when one passes the light budget the [design notes](material-3-expressive.md#n-oled-care) give; the `tvtheme-*` goldens show the Settings row, the picker, the Keep sheet and the offer.

The client's parts have their own tests. `native-motion` checks the springs
against a reference integrator, velocity kept on retarget, the bezier curves and
the stagger on a fake clock. `native-kit` holds every component's geometry to the
numbers in `native-tv/design/metrics.json`, and `native-kit-tokens` fails when
`src/ui/kit/tokens.hpp` or `palette.cpp` is stale against `native-tv/design/tokens.json`
and `native-tv/design/themes/` (`tools/gen_tokens.py` regenerates them). `native-raster` renders the SDF fill, ring,
shadow, gradient, clip and a Home-shaped frame on the CPU and compares them with
the PPMs in `tests/fixtures/raster/` (`NATIVETV_UPDATE_GOLDEN=1` rewrites them
after an intended change), and checks that a shape drawn as a flat core inside a
distance-field rim paints what one field quad over all of it does, and that the
field stays on rims; `native-renderer-gl` draws the same scenes on the GPU
and compares them with that raster, and is skipped (exit 77) with no GL context.
`native-tv-name` (`tests/tv_name.cpp`) names the TV from its model (`OLED65B3PUA` is `B3`,
`OLED42C24LA` `C2`, `55UQ8000PUA` `UQ8000`, nothing known `LGTV`), over the model of every
`stats-*.json` fixture. `native-setup` (`tests/setup_screen.cpp`) drives first-run setup the way a person does,
with scripted keys and the server's answers handed back by the test: the whole path on a TV with
and without Always-on, the name step with its optimistic write and refusal (the answers to the layer's
writes come on `w:<key>` with the sequence it was given), the admin PIN step (the default in one press,
four digits typed on the digit pad, Done refused with fewer, the server's refusal, the session handed to
the services, the steps and dots counted without the step on a TV that has a PIN, and not recounted
when the restarted server answers `adminPin: true`), the PIN prompt that any 403 with `pin: true`
opens (an unrelated 403 does not; once at a time; a wrong PIN, a lock-out, a server that does not
answer, a PIN removed meanwhile; Back cancels; the unlock returns to where the prompt came from and
the refused action is not repeated; never over the first-run pages, but over Settings' phone-only
entry), the restart after the network choice and the trouble page after 60 failed
tries, the phone link refused, expired, never connecting and connecting, Back and Left, Settings'
phone-only entry, the dry run, typing the broker on the TV (and its refusals), the pointer, the
keyboard pad (layers, capitals, caret, limits, spring press) and the QR layout (whole-pixel
modules inside the tile). `native-setup-flow` (`tests/setup_flow.py` with `setup_flow.cpp`) runs the
same path with the real HTTP adapter against `tests/setup_fixture.py` and checks what the server
wrote to its wiped data root and in what order. The stand-in guards `POST /api/settings` with the
session the PIN step answers, as the daemon does, so the broker reaching it shows that the adapter sent
`X-Admin-Session`. It also launches the client as the tile, Home and
Settings do on that wiped root (they must open the welcome page, and Settings' own `setup:handoff`
entry must stay put) and again once setup is done (they must open what they were asked for).
`native-setup-daemon` (`tests/setup_daemon.py`) runs the same first run against the real
`cleantv-daemon` without Node, over a wiped data root and with its stand-in luna-send, as far as
the broker typed on the TV (written under the session of the default PIN the run chose), and reads back
what the daemon wrote (`config.json`, the main profile in `home.json`, `admin-pin.json`, the restarts it
asked for), then marks setup done and launches again. `native-qr-capture` (`tests/qr_capture.py`)
captures the handoff page and compares every module of the code on it with qrcodegen's matrix
(no QR decoder is installed, so the pixels are read instead); it skips with no GL context.
`native-atlas` covers glyph packing, text measuring, ellipsis and wrapping,
`native-image-loader` the off-thread decode, the cache limit and the upload
budget, and `native-woff-to-ttf` that a WOFF packed from each bundled Google Sans Flex TTF unpacks
to the same bytes.

What the Node release answered is held as recorded goldens (`ha-golden.json`, `prometheus-golden.json`,
`mqtt-publish.json`, `stats-fields.json` in `native-tv/tests/fixtures/`).

`native-mqtt-publish` holds the daemon's telemetry payload (`daemon/mqtt_publish_payload`: the whole stats read
with LG's settings, the switched-off flag, the watch summary and PicCap's power, the last app standing in while
the TV is off) to the payloads recorded for all seven captured `/api/stats` responses in
three states (21 cases, held in `tests/fixtures/mqtt-publish.json`).
`test_native_mqtt_production_uses_live_identity_topics_and_status` also checks the discovery device record carries the
model and firmware the TV reports, that the daemon's media snapshot is no state topic and `<prefix>/update` is cleared,
and that the TV's sensors are offered; `native-stats-collector` holds the device, picture modes and sound outputs
discovery takes from the stats read. It also checks the published telemetry carries what
Home Assistant's entities read and not the apps, temperature history or CPU times, that the device record carries
the network address, that the PicCap switch and its state topic follow PicCap answering, and that
`/_internal/mqtt/forget` (uninstall) clears every retained topic and disconnects cleanly. `native-history` covers
the watch summary.

`--service-only --out native-tv/build-service --test` builds the worker and its
four suites using json-c, threads and Python.
`build.py` auto-detects `ccache` and uses it as the compiler launcher when it
is installed; `--no-ccache` disables it. That reduces clean or header-touching
rebuilds, not CTest runtime. It also generates new build directories with Ninja
when installed, which makes no-op and incremental rebuilds faster; CI installs
`ninja-build` for this. CI installs `ccache` too and keeps its cache between runs
(`actions/cache`, keyed on the commit and restored from the latest earlier run), so
a run compiles only what its change touched: a cold run took 152 s for 502 objects.

For a native code change, build only the affected target and run only its
related CTest cases. For example, the managed app install front door can be
checked with:

```sh
python3 native-tv/build.py --service-only \
  --out native-tv/build-host-ninja \
  --target cleantv-daemon \
  --target native-app-catalog-frontdoor-tests \
  --test-filter '^(native-app-catalog-frontdoor|native-daemon-runtime-test_native_apps_uninstall_sideload_and_repo_routes)$' \
  --build-jobs 8 --test-jobs 2
```

The existing Ninja tree rebuilds only stale objects, while the filter prevents
CTest from starting unrelated suites. Use a separate `--out` tree with
`--sanitize` for sanitizer coverage; compiler flags differ, so those objects
need their own build directory.

Metrics fixtures cover page size, names with parentheses, malformed/disappearing
processes, CPU deltas, counter resets and recycled PIDs.
`system_metrics.py` exercises native memory/swap, temperature sources/units,
clock formats, eMMC regions, CPU modes and boot time, online/present core ranges,
LG load slots, uptime/load-average parsing, interface ranking, MAC validation,
Wi-Fi units, picture-engine window/HDR parsing, Magic Remote pairing facts,
missing/malformed files, bounded reads and real `statvfs` app-storage counters. The shared snapshot fixture also supplies the daemon
runtime tests. CPU window arithmetic and Home Assistant's
publish baseline are covered by the stats collector tests against synthetic native counters. Cold
stats tests hold the native reply, then verify partial data, timeout ownership
and late-reply rejection. `native-tv/tests/stats_collector.cpp` runs the native
`/api/stats` collector against a scripted TV: the always-on, input-key, live-read,
play-state, power, hostname, sound/volume, HDMI, apps and device cases,
a live group's answer standing in for a read, the `luna-send` calls of a minute of
polling every 10 s (printed, and bounded with the subscriptions delivering),
the 0.4 s reuse, the early (`fast=1`)
read, and how expire, clear, forget and the volume refusal are taken. `native-tv/tests/retired_files.cpp` runs the start-up removal of files earlier releases
installed (two cases on temporary folders).

`native-services-keeper` (`tests/services_keeper.cpp`) runs what the daemon does for switched-off background services besides
the toggle, on a fake root with scripted programs: at start, dropping the retired ids, removing the old init script, lifting the
masks, binding the stubs and rewriting the boot hook, and the five-minute stop of a switched-off service found
running (unit, job and the delayed signal). The hook text is held to the boot hook text of the earlier release for five lists of
services with every program present (`tests/fixtures/boot-scripts.json`, a recording that is kept as it is and not
regenerated). `test_native_services_keeper_runs_at_start_only_when_switched_on` starts
the daemon with and without `TVWEB_NATIVE_SERVICES=1`. The Alexa key on JavaScript-filter firmware is part of
`test_native_apps_list_projection_and_context_fallback` (saved and written to configd like Netflix, no app block).

`native-update-blocker` (`tests/update_blocker.cpp`) runs the firmware update block on a fake root, with the stand-in
`luna-send` in its `updates` mode (LG's `support` settings and the updater's status, kept in the file
`NATIVETV_FAKE_LUNA_UPDATES`) and a scripted iptables: the first check applying every layer and a second changing nothing,
the 30 s guard cancelling a download but not an install or a USB update, switching off putting back the settings, and
an iptables without `-w`. `daemon_runtime.py` sets `TVWEB_UPDATE_BLOCK=0`, so the daemons it starts leave the block out
of the luna calls those tests record.

`native-mqtt-client` (`tests/mqtt_client.cpp`) also runs its cases against a scripted broker, one thread
per connection: CONNACK 4 and 5 are reported as "bad username or password" and "not authorized", a PINGRESP replaces the
connect time as the latency, a broker that never answers a ping is dropped and the client connects again, and a broker
that leaves its end open after DISCONNECT does not hold up the reconnect. `native-mqtt-tls`
holds that a custom CA is trusted when given and an untrusted one is refused, and
`native-mqtt-command-router` that a remote key asks for no telemetry read and other commands do. `native-names` holds
the full state table (which states have the screen on, and that an unknown or missing state is off) and
`native-mqtt-state` that a screen reported on while the system is off stays OFF. `native-hdmi-inputs` covers an input the map
marks `none` and a TV with no map; `native-history` the screen-off and screen-saver
splits; `native-mqtt-telemetry` the 1.5 s gap and the coalescing of state pushes;
`native-syslog-forwarder` a destination given as IPv6 (skipped where the host has no IPv6 loopback);
`test_native_game_without_the_service_is_not_asked_again` a TV that has no Game
Optimizer pipeline being asked once. `native-piccap` checks the start-up migration of an old `piccap.enabled`
(false becomes PicCap unticked in `mqtt.entities.disabled`, the key and an empty section go) and
`test_native_start_migrates_the_old_piccap_enabled_key` that the daemon saves it at start.

`native-lg-settings` (`tests/lg_settings.cpp`) checks that the one- and two-minute screen-saver choices stay outside LG's settings writes. `native-screen-time-runtime` (`tests/screen_time_enforcer.cpp`) checks the idle start request, remote-key reset, and the playback, HDMI and live-state guards.

`native-lg-settings` also covers only the rows the TV
reports, the stored value of a switch, choice or number and which values a row takes, choices and ranges
from the TV's description (numbers kept as text written as text), a value outside the list shown by its
own name, a per-port row giving way to the one setting, the greyable rows, rows outside the table refused,
the sound output names, the value a row shows being the one the TV's dimension names when it differs from the stored one
(the sound output on a speaker, stored as HDMI ARC), the log upload rows, which LG stores as `true` or `false`, read from the `option` category, whose off is recorded
for putting back, and the backup restore of each kind of row. `test_native_log_uploads_are_held_off` starts the
daemon with an upload recorded off (`lgsettings-held.json`) and the stand-in TV (`NATIVETV_FAKE_LUNA_MODE=log-uploads`,
`option` read from `NATIVETV_FAKE_OPTION_SETTINGS_FILE`) reporting it on again: it is written off, as a boolean, 300 ms after
the start (`TVWEB_HELD_SETTINGS_DELAY_MS`; 60 s on a TV), the one that is off is left alone, the Privacy read has both rows and
offers the one that is on in its summary, and a switch written off is recorded and one written on is dropped.
`native-sam-rescan-manager`
(`tests/sam_rescan_manager.cpp`, with `tests/sam_fake_tv.py` as `luna-send` and a stand-in `/bin/sh` in a fake
root) covers the blocked-list nudge put back exactly and serialized, a failed restore
retried, one app reread with a block and a release (refused, lost and repeated releases), the waits for sam,
and the restart that follows when sam does not catch up. `native-home-screen-manager`
(`tests/home_screen_manager.cpp`) covers what the
manager owns: the webOS 9 parts written as a marked layout, the last part kept, the Native Tv Home
layout left alone, restore removing only what was written here, the empty starting layout, the recorded input
tiles, the webOS 10 overlay behind the experimental switch with its row heights, a reapply after a TV
restart, and the home app found by its arguments on a restart (children of the test). The input tiles'
launch points are the front door's and are covered by the Home screen runtime tests. The lost and dropped
screen saver cases are in
`native-screensaver-control`. `native-apps-state` covers `launcherNeedsRefresh` (`daemon/apps_state`): sam is read again after an install or uninstall only when tiles are hidden (not on
a Homebrew Channel install) or sam was restarted since start, and never where tile hiding is not allowed; the
front door runs it after both.

`native-launcher-sync` (`tests/launcher_sync.cpp`) covers the port and the appinfo of the installed launcher pages:
the `var PORT = n; // cleantv:port` line of each installed launcher page follows the dashboard port, idempotently,
skipping absent or unmarked pages and ports outside 1-65535, `appinfo.json` gets `resolution` 1920x1080, and the
page that ships (the Homebrew Channel app's; the dashboard tile and Native Tv Home are the native client, with no page)
carries the marker at port 8080; the daemon runs it at every start. `native-tv-app-manager`
(`tests/tv_app_manager.cpp`) runs `TvAppManager` against a stand-in `install-app.sh`: the last line is the answer,
and the start-up refresh covers the tile and then the splash. `native-install-app` (`tests/install_app.py`) runs the
real `install-app.sh` against a stand-in `luna-send` that unpacks the package it builds: a native app is installed
whole (executable bit, fonts, icons, libraries, licences) and not offered without its executable, a refresh leaves a
current app alone, replaces a stale one and waits while the app is open. On a
Homebrew Channel install the native app is registered with `"visible": false` and reported `managed`, one added with a
tile before is reinstalled without it, and the splash's manifest is left as it is. The port refusals are in
`test_native_server_tab_controls`. `native-devtools-firewall` (`tests/devtools_firewall.cpp`, scripted `iptables`/`ip6tables` in a fake root)
covers the rule per family, `closed`, `open`, `unsupported` and `off`, the tools found in
`/sbin`, and `allowNetworkDebugger` taking a rule out.
`native-game-frame-rate` (`tests/game_frame_rate.cpp`, a scripted `luna-send` following feed files)
covers the stats' one-shot read cached on the bound pipeline, the Game tab's stream sharing the bind
and serving the stats, a dead pipeline rebound afresh, webOS 5's sublist strings, a bind that never answers,
and a TV without the service not asked again (the 15 s and 300 s timers are not waited out). `native-hdmi-inputs`
reads a C4's and a C9's real receiver status files: the signal follows the receiver the
map gives each input, the base table, a C9 without a map, an input marked none, and the pixel clocks;
`test_native_hdmi_receiver_map_is_asked_until_configd_answers` that no answer is asked again and a refusal is final.
`native-history` also covers the opt-in, hour split, restart and time zone cases.
`native-hostname-cache` (`tests/hostname_cache.cpp`) covers a name
or none kept an hour per address, a stale name kept while it is redone, a timeout is none and its late answer
is dropped, a new address asked at once, and the caller never waits. `native-static-assets`
(`tests/http_static_assets.cpp`) holds that the TV pages never load the phone page, which is
assembled once on its first request, compressed, with missing parts reported and not retried.

`native-ha-config-example` (`tests/ha_config_example.py`) renders the Home Assistant configuration the MQTT tab
generates (`haConfigText` in `web/ui/mqtt.js`) with Node and compares it, parsed, with the YAML in
[Home Assistant](../integrations/home-assistant.md), so the card and the page cannot drift; it is skipped without
Node or PyYAML. `native-ha-golden` (`tests/ha_golden.py`) and `native-prometheus-golden` (`tests/prometheus_golden.py`) hold
the entity catalogue, the capability filter, the discovery payloads and the Prometheus text to answers recorded from the
earlier Node release (`tests/fixtures/ha-golden.json`, `prometheus-golden.json`), so they need no Node. The Prometheus golden carries the `nativetv_` names. `test_native_power_timer_writes`
holds the power timers (the days bitmask, a timer that is off only stored, one that is on switched off, changed and on
again, the Live TV no-channel switch to Home and its absence on webOS 3-5, bad times and days refused); the stored
settings come from the file in `NATIVETV_FAKE_TIME_SETTINGS_FILE` and a Home app missing from the marker named by
`NATIVETV_FAKE_NO_HOME_APP`. The settings routes and the config file are held by `test_native_json_body_guards` (content type, origin and JSON
shape before any action), `native-config-settings` (the defaults, an empty form's two errors, a broker address with a scheme, path or space and a device name with `<`, `>` or a control character refused, the icon switch) and `native-config`
(a writer behind a live config lock is waited for, its update kept). The protected ids are held by
`native-app-list` (an empty id is protected) and `test_native_tile_hiding_flag_and_hidden_list` (the flag file, a hidden list
with no flag, an explicit 0, protected ids dropped from the list). `native-adblock` holds the built-in tables (both address families for every host, the common ad networks, unique hosts under 24 KiB with the TV's country known and 32 KiB for the Everything tier before it is, the
playback and platform hosts left reachable), the names refreshed from Glasshouse's lists by tier (and that the Everything tier's stay reachable
on Ads & telemetry, and that the clock servers, `tv.wiselg.com` and `nextlgsdp.com`, and the one report host the ads tier has under the latter,
wait for the clock), the country's clock server told from the others (what the AirPlay key check follows), and another tool's `0.0.0.0` lines kept
through a rewrite of the table (and the table's own dropped), and the clean-up at start of what the removed device-scan switch left (its file and its
lines in a mounted table), and `native-adblock-manager`
(`tests/adblock_manager.cpp`) the SDP grace period (a valid clock at restart, a cold boot waiting for SDP, webOS 4 without `timeValid`, the ads
tier waiting for its report host only, `tv.wiselg.com` blocked with `nextlgsdp.com`, and the AirPlay folder in `/tmp/mfi_key_requested` kept while the
country's time server is blocked and removed with it, with a file there replaced and a directory with something else in it left; the
120 s wait for a time from another source is not run). `native-oled-care` covers the OLED protections through
`oledStatsObject`. Nine targets that check with `assert()` are built with `-UNDEBUG`, as a Release build otherwise
compiles every check away.

`native-mqtt-state` also covers the window state (an empty focus that lasts under 200 ms is not
published, whatever other window event arrives meanwhile; standby releases the remote at once; a reconnect
republishes) and the window-less TV (no `control_app_id`). `native-state-subscriptions`
checks that a window group refused as an unknown method is not asked again and a busy one is, and `native-luna`
that an indented reply split across writes, with a brace inside a string, is read whole. `native-apps-state`
holds the tile-hiding carry-over (the daemon saves `allowTileHiding` at start
where an install has it running, except on webOS 10 and later without the experimental switch). The runtime
suite adds the version shown with matching build metadata only and a restart that waits for
an install started after the settings save. The suites `test-dashboard-nav.js`, `test-dashboard-search.js`, `test-mqtt-save-ui.js`, `test-i18n.js`, `test-token-url.js`, `test-admin-session.js`, `test-release-card.js`, `test-home-boot.js` and `test-hbc-launch.js` load the shipped sources (`native-tv/web/ui/`,
`native-tv/assets/google-tv/`, `native-tv/lifecycle/50-cleantv.sh` and `hbc/app/index.html`) and run on the host with
`node native-tv/tests/ui/run.js`. `test-hbc-launch.js` runs the Homebrew launcher with a stand-in server and webOS service bridge. It covers first run, an existing server, one repair after a launch refusal, and an error if setup or launch still fails. `test-i18n.js` runs the string loader (`ui/i18n.js`) against a stand-in page, address bar, storage and network: the language is picked from `?lang=`, then the stored choice, then the browser's (`pt-BR` is `pt-br`'s file, any other `pt-` region is `pt`'s, `fr`, `ru` and the other six pick their own, and Arabic puts `dir="rtl"` on the page); the dictionary is read once, synchronously; English that no longer matches an entry's `from` is shown as it is; `data-t` text and attributes are translated in place; the `X-Native-Tv-Lang` header goes on requests to the TV and not to other sites; and the Server tab's list offers the nine languages, stores a choice and drops `?lang=` before reloading. `test-admin-session.js` runs the fetch wrapper of `ui/core.js` against a stand-in network: the admin session goes out with API requests only, a 403 that says `pin:true` raises the unlock prompt and retries once, a cancelled prompt leaves the refusal, and a 401 raises the passcode screen. `test-ntp-row.js` runs the Server tab's network time status line against the shapes the server sends, among them a clock that stayed out after a set. `test-remote-key-note.js` runs the Apps tab's remote-key change against a plain success, a failure and a success with a note, which the server sends where the TV will not stop Alexa from launching. `test-sam-reread-app.js` runs the boot hook's `sam_reread_app` with only `luna-send` replaced: a release is asked first, and nothing is blocked where sam has none. `test-dashboard-nav.js` holds the phone dashboard's sections and tabs
against `ui.html` (the 13 panels, five sections, the tab buttons the scripts reveal), the Android wrapper's
`navState` call, and the `?theme=` and `data-theme` behaviour. `test-hdmi-grid.js` runs `hdmiTable()` from `ui/lgsettings.js` and holds that no column of the HDMI inputs
table keeps a minimum width: three of them once did (150, 130 and 130 px), which pushed the Audio format column off a 390 px phone. `test-lg-uploads-ui.js` runs `renderLgSettings()` and its click handler from the same file: the Privacy tab's "Log uploads to LG" section shows only where the TV reports an upload setting, counts the switches that are on, has no master switch, and sends `lgSetting` for the row clicked. `test-wifi-name.js` runs `tick()` from `ui/readouts.js` against one stats answer and holds that the Network row shows a Wi-Fi name with `&`, `<` or `"` as typed: the row writes its sub-line as text, and a name escaped first showed "Home &amp; Garden". `test-release-card.js` runs `renderRelease()` from `ui/server.js` against the shapes the server sends for the Updates card: a newer release that can be installed from the card and one that cannot, an update at each stage and one that failed (beside its own release only), none, a failed check (beside the last good answer or alone), a check under way, and no release check at all; then the Install button's confirmation and the page's wait for the server to come back with the new version, or to say it failed. `test-pwa.js` holds the install contract: `ui.html` links a manifest with a name, the start URL `/`, standalone display, the page's theme colour and 192, 512 and maskable icons that are PNGs of the size they claim, and the service worker (`assets/pwa/sw.js`) answers page navigations only, with an offline page when the TV is unreachable, and never caches.

`test-remote-keys-filter.js` runs the TV's key filter (`assets/remotekeys-filter.js`) against stand-ins for the compositor's objects: Screen off, Power off, an app, a media control, OK (key code 28, once per press), and Home Assistant, which does nothing on the TV and is not opened as an app; and Home pressed while Native Tv Home is starting, held from LG's filters, with the starting notice until sam reports Native Tv Home's `main` (`nativetv-home`) for `com.webos.app.home`, and then opened. `test-remote-keys-tiles.js` runs `renderRemoteKeys()` and `toggleRemoteKey()` from `ui/apps.js`: the regional and assistant buttons are grouped (Globoplay and Shahid folded away as buttons of other countries' remotes), a key set to Home Assistant shows so, and Home Assistant is a choice only on a key whose row says it receives the presses, with the microphone's note. `native-remote-buttons` reads every reported button from its evdev code and its Qt code in LG's input log (whole numbers only), through a device file as well, and holds that the Remote Button entity declares each as an event type, since Home Assistant drops an undeclared one. `native-remote-keys-catalog` holds the Movies, Microphone, Globoplay and Shahid rows with their countries, the Ivi, Okko, Kinopoisk and LG Shop rows of webOS 11 (offered only where LG has them switched on, written and put back like the other streaming buttons), OK among the buttons, and the Home Assistant choice (offered only with MQTT on, on the reported keys, with neither control switch needed). `test_native_apps_list_projection_and_context_fallback` in `daemon_runtime.py` sets a key to Home Assistant over HTTP, with MQTT on, and has a key whose presses are not reported refused.

`native-luna` also covers the urgent call's one extra slot (one key press at a time, ahead of the
normal calls waiting), a child killed before answering run once more and then given up on, a
timeout never retried, and calls logged at the debug level only, against a scripted `luna-send`.
`native-control-command` holds the whole RCU navigation and media key tables. `native-backup` checks
which daily backup is due (named by the UTC date; none while off or before 2026) and that a pruned
or temporary one cannot be read. `native-release-check` holds the version comparison (numbers, not text; only x.y.z counts), refuses a manifest that is another app's, malformed or hashless, builds the release links from the version rather than from the manifest, reads a release's own manifest only when it names that release's package, and times the daily check (a day after an answer, an hour after a failure). `native-release-update` runs the update's state machine (`service/release_update`) against scripted steps: they run in order with the file removed before the app's installer, each failure stops the update there with its reason and nothing after it runs, a manifest that differs from the one the check saw stops it before the download, one update runs at a time, a failed one can be tried again, an installer that returns is a server that did not restart, a shutdown does not wait for the installer, and an update the app's installer put back is reported after the restart. `test_native_release_update_installs_only_a_verified_package` in the runtime suite runs the daemon with a release server on the same computer standing in for GitHub, a stand-in `luna-send` for the TV's app installer and a stand-in `install.sh`: no check yet, a version that is not the latest found, a `deploy.sh` install, a changed manifest, manifests naming another file, version or app, a missing package, a package that does not match the checksum, each leaving the TV as it was, with nothing downloaded left behind and the TV's app installer not called; then an app installer that refuses, one that says it installed what the app's files do not show (the app's `install.sh` is not run), an `install.sh` that refuses, one that returns and one that restarts the server, each with the download gone before `install.sh` ran and the TV given exactly the package that was checked, and an app install refused while the update runs, an update refused while an app install
works and the confirmation of a waiting install refused while an update does, a staging
folder that is a link (whose target is left alone and not emptied) or that others can write to,
and the installer run with the argument `update`. `native-mqtt-command-router` checks that an
`installRelease` command is not routed, and `native-app-package-fetcher` that
`downloadHttps` refuses an address that is not https (or `127.0.0.1`) and a sixth redirect while
the ordinary fetch follows them. The runtime suite checks that a sound output change the audio
service never reports is answered after 4 s, and that a refused volume change stops `/api/stats`
offering volume control on that output.

`native-install-jobs` runs the install job coordinator (`TVWEB_NATIVE_INSTALL=1`) against scripted
downloads, inspections, previews and installs: 37 scenarios held in
`tests/fixtures/install-jobs.json` (states, final snapshot and wording), then a held download cancelled, the busy refusal, an expiring preview,
recovery of an interrupted job and failing job-record writes. The runtime suite uploads a package,
previews, confirms with root, installs and cancels a second upload.

`native-home-orchestrator` runs the sequences around the daemon's Home routes
(`TVWEB_NATIVE_HOME_ORCH=1`): the start-up sequence, the wake from standby that opens Native Tv Home
over the input LG put in front, and LG's auto launch following the screen. 43 scenarios held in
`tests/fixtures/home-orchestrator.json`, run on a virtual clock (the calls made to the
TV, in order, and the config left; a switch-off is recorded
as its first call, `release`), then a failing switch-off, a lost inferred save, coalesced syncs, a
stopped orchestrator and a timer firing after its wake was cancelled. The runtime suite checks that the
daemon reads what earlier builds left only with the flag.

`native-home-crash-breaker` checks the count that gives LG's Home back when the native client keeps
failing: three exits within two minutes trip it, two do not, an exit a window old is forgotten, and a
tripped breaker stays tripped (more exits, and time, do not clear it) until it is reset. The same
executable as `native-home-orchestrator` goes on to run the watch itself on the virtual clock: three crashes (Native Tv
Home gone from the running list as nothing, or an input, comes to the front) give LG's Home back once, clear the Home key's
starting notice and put auto launch back; an input or an app opened from Home (Home still listed), an app opened with Home
closed behind it, a running list that cannot be read, standby, a screen that is off, LG's Home opened on purpose, no
takeover in place and Home switched off count nothing; the Native Tv tile's own client is closed whenever Native Tv Home
comes to the front (a refusal, the app not running, is not logged), and left alone while it is in front and without
Native Tv Home in place; a tripped orchestrator takes nothing again (no wake open, no later crash counts) until `rearm()`; a failed release
is logged; and a probe that refuses at start gives LG's Home the place without switching Home off, where a webOS version
that is not offered still switches it off. Where the TV needs it (webOS 10 and later), the
preload manager is told not to keep LG's Home loaded once a minute, and when the screen comes on, only while Home holds
the place and LG's Home is not open on purpose, not after LG's Home was given back, and a refusal is logged once; with no
such dependency (webOS 9) no timer runs. The takeover lifecycle test in the runtime suite checks the calls
themselves against the stand-in `luna-send`: `isEnabled` false for `com.webos.app.home` after a takeover on webOS 11 (by
the route, the dashboard's switch-on and the boot hook's `--takeover-home`), true after a release that unmounted
something, nothing after a refused takeover or a release of what was not held, and nothing at all on webOS 9.

`native-home-probe-gate` runs stand-in clients (shell scripts) through the real child runner: exits 0, 10, 11, 12 and
13 and any other exit are classified, a missing or non-executable file, a hang and a crash are refused, 10 and 11 are
tried again (a display that comes up on the third try passes, one that never does ends on the last answer) and 12 is
not, a verdict that cannot change (ok, 12, 13) is kept in memory and on disk for the same file and firmware and asked
again for another file, firmware or `force`, one that may be timing (10, 11, a timeout) is never kept, what the status
route reports follows the file (a replaced client is not reported as refused), and a refusal gives `supported` the
reason with the exit in it. By default the client is the dashboard app's payload (`assets/dashboard-app/cleantv-tv`), run
directly, with `XDG_RUNTIME_DIR` where the TV has `/tmp/xdg`. The runtime suite adds `test_native_home_probe_gate` (the dashboard's
switch-on refused with the exit, the status route's `supported` and `nativeClient` (a refusal that may be timing leaves the switch
offered), the switch-on probing again, the boot
hook's `--takeover-home` exiting 4 on a refusal and on no client file, and the kept verdict sparing the boot's probe) and
`test_native_home_crash_breaker` (the daemon against the stand-in `luna-send`: foreground and running lists
scripted from files; apps and inputs opened from Home, and Home closed behind an app, counting nothing; the tile's client
closed with `closeByAppId` as Home comes back, and not while it is in front; three crashes giving LG's Home back with Home still on and the notice
cleared, nothing taking the place again, switching Home on again doing so, a restart doing so, and a probe that now
refuses giving it back at start) and `test_native_home_needs_no_tile` (with sam not knowing `io.github.leonardpitzu.cleantv.dashboard`, the
switch-on and `--takeover-home` still take the place, sam reading Native Tv Home's manifest and LG's again after; a
payload without the client refused with nothing mounted; the developer client `com.tvweb.native` deleted at start with
its package folder, the tile's app kept). `test_native_home_takeover_lifecycle` checks what is staged: the client's files
without the dashboard app's manifest, package manifest and installer, the executable made 0755 with the source's time, the
`nativetv-home` script that sets `APPID`, and the native manifest sam must report; an unchanged copy left as it is, a new
client replacing the old file by rename, and an earlier release's `index.html` and `home-snapshot.jpg` deleted.

`native-retired-files` also checks `removeRetiredApps`: the developer client's two folders go whole and count once,
the tile's app and a missing apps folder are left alone.

`native-retired-files` also holds that the dashboard's dictionary, `assets/i18n/es.json`, is not retired: the daemon deleted
it at every start while an earlier release listed it. `native-say` (`tests/say.cpp`) holds the translation of the daemon's messages
for a dashboard in another language: only the display fields change and a raw value that reads like a message does not, values and
messages inside values keep their place, a language is listed from `<xx>.json` and `<xx>-<yy>.json` (`pt-br.json`) and read when a request first asks for it, English that changed since the entry was made, an empty or malformed entry and a
missing key show the English, a body with nothing to change is sent as it came, memory stays bounded (the oldest message
with values is forgotten once the table fills), and four threads making messages while others are translated stay consistent.
`native-http-server` checks that `HttpExchange::respond()` translates a JSON answer when the exchange has a language and leaves
other content types, other languages and requests with none alone. The `test_native_dashboard_language_header_translates_json`
case of `daemon_runtime.py` runs the daemon with the real `native-tv/assets/i18n/es.json`: `/api/screensaver` answers in
English without `X-Native-Tv-Lang` (or with another language, a bare `en`, `pt` without a file of its own or an odd value) and with Spanish names and
descriptions, with the same ids and states, with `es`; an error from `/api/control` is translated with a matching
`Content-Length`, in Spanish with `es` and in Brazilian Portuguese with `pt-br` or `PT-BR`; and the dictionaries are served as assets.

The end-to-end cases (`native-tv/tests/e2e`, run against a real TV with `NATIVETV_TV_HOST`) run the client as the tile's
app. Four flow cases (`E2E-080` to `E2E-083`, `requires: ["takeover"]`, so only with `--allow takeover`) switch Home on,
send the Home key from an HDMI input and check Native Tv Home (`com.webos.app.home`, the native client) is in front within 5 s
and stays, send Back and Home on Native Tv Home and check it stays in front, and switch Home off and close the Native Tv app
(one left running refuses every case that starts one). They run `native-tv/tests/e2e/scripts/home-flow.js` under the TV's Node, which calls the
server on loopback (no token) and reads the app in front from the app manager; the steps are a closed vocabulary that
`run.py --check` enforces, and the flow script itself runs on the host against a stand-in server and `luna-send` in
`test_runner.py`.

`native-tv/tests/tv-metrics.js` runs with the TV's own Node (LG ships one) against its loopback
API and invokes the native worker directly for snapshot-only fields. It checks
system metrics, process responses and the HDR/HDMI capability flags against the
TV filesystem; it also observes the CPU worker and requires concurrent CPU
requests to share one sample. It makes no writes and has a fifteen-second
deadline. A custom port is passed as `node - PORT` when the script is piped over
SSH. The check passed on B3/webOS 10.3.2.
The native metrics screen also rendered the live snapshot at 1920×1080 on that
TV; its capture was reviewed. Seven standalone system reads, including worker
startup, measured 10.3 ms median and 19.0 ms maximum.

`runtime_package.py` covers invalid runtime ABI/dependencies, file hashes,
executable permissions and reproducible archives, and that the client is staged
with the fonts, icons and licences it opens (`CLIENT_ASSETS` in
`tools/runtime_payload.py`), each listed with its hash in the client's
`runtime.json`, in both the dashboard tile's and the splash's folders. Isolated Homebrew installer
fixtures exercise fresh install, upgrade with config/layout preserved,
same-version component repair, newer-runtime preservation and rejection of an
incomplete or absent payload before installed files change. They also run the
update's safety net against a stand-in `cleantvctl` whose restart writes the
heartbeat unless the daemon is the broken one the test builds: an upgrade is
reported once the new server has written it and keeps no copy afterwards; one
whose server does not come up gets every replaced file back, the old server
restarted and the reason recorded; one that cannot copy the files it replaces
changes nothing and restarts nothing; a new attempt forgets the last
failure; a daemon that writes its heartbeat and then dies, is started again under
another pid or stops writing it is not up either, and an upgrade is reported only
after the settle time; two runs at once, a lock left by a gone pid or by a pid from
another boot, and one held by a live run are each answered or taken over as they
should be, and the lock goes when a run fails or is stopped by a signal; an update
that was put back is not tried again by opening the app, only by `update` or a newer
package; the old files are kept by hard link, and copied where `ln` fails. Package fixtures
also require an ARM worker and reject missing builds before deployment, and
`deploy.sh`'s telnet probe is run against a listening and a closed port, with a
stand-in `nc` and without one: it believes `nc`'s yes, and tries bash's own
`/dev/tcp` after its no or when the host has none. Its install bundle is written as owned by
root, so an account with a group ID too large for ustar (upstream Glasshouse #924)
still deploys: a stand-in `tar` takes `--owner`, only `--uid`, or neither, and the
computer's own `tar` makes a bundle whose entries are all root's.
`cleantvctl_test.sh` (`native-cleantvctl`, Linux only) runs the watchdog against a stand-in daemon.
`cleantvctl_scope_test.sh` (`native-cleantvctl-scope`, any computer) runs `start` and `restart`
against stand-in `systemd-run` and `start-stop-daemon`: on a TV they run once, under
`systemd-run --scope` after a probe, and they run where they are off a TV, where
`systemd-run` is missing or refuses, inside a scope already, and for `stop` and `status`.
`scripts/build-ipk.py
--native-build native-tv/build-webos` includes the shared runtime payload;
the packager defaults to `native-tv/build-webos` and fails when it is missing. The TV check
observes the canonical `/var/lib/cleantv/native/cleantv-service` process.

`--sanitize --out native-tv/build-sanitize --test` enables the same sanitizer
checks locally. `tests/smoke/content.json` and `dashboard.json` are bounded,
read-only hardware scripts for `deploy.py --script`. The content script (search, a
result's details, the Quick drawer and its picture list, Profiles, the profile
editor) needs TMDB discovery enabled and one profile; run with `--time` against
`tests/home_fixture.py` and a title from its feed in place of "Stranger Things", it
runs on the host. Hardware captures must also be reviewed:
scene assertions alone cannot detect font clipping or GPU capture faults.
A separately installed ARM IPK also passed normal app-manager launch,
background/resume, close and cold relaunch on OLED65B3PUA/webOS 10.3.2.
Up/Right/OK/Back injected through the TV input service also opened and closed
the native Quick settings drawer; compositor captures verified the result.
The [native README](https://github.com/ihtisham1211/native-tv/blob/main/native-tv/README.md) records tested hardware and
migration limits.

The daemon's remote-key reconcile (`/_internal/remote-keys/apply`, secret-guarded) does the start-up, settings-change, power and half-hourly reapply of the keys, the Home key and the starting message. `test_native_webos11_remote_keys_read_and_write` calls the route (refused without the secret). It also waits past the log
watcher's 200 ms poll after the AI key is restored and checks the LG record has not come back: `JsonFile::load()` restores a
missing file from its `.last-good` copy, so a record deleted on purpose now takes the copy with it.

## End-to-end tests on a TV

`native-tv/tests/e2e/` holds the cases that only a real TV can answer: the client's probe, the
screens on the B3's GPU, frame intervals under scripted keys, and the idle dim. `cases.json` lists
them (id `E2E-nnn`, title, purpose, screen, key script in `scripts/`, duration, the steps and the
pass criteria), and `run.py` (Python's standard library only) runs them over ssh.

```
export NATIVETV_TV_HOST=ADDRESS          # or USER@ADDRESS; the user defaults to root
export NATIVETV_SSH_KEY=PATH             # optional: the private key (default: ssh's own)
export NATIVETV_SSH_KNOWN_HOSTS=PATH     # optional: the known-hosts file (default: ssh's own)
python3 native-tv/tests/e2e/run.py --list
python3 native-tv/tests/e2e/run.py --show E2E-030   # the case and the commands it runs
python3 native-tv/tests/e2e/run.py --case E2E-030 --case E2E-041
python3 native-tv/tests/e2e/run.py --all --report report.md   # .json for the full metrics
```

Without `NATIVETV_TV_HOST` the run options exit 77, so the CTest entry `native-e2e-tv` shows
as skipped and nothing runs in CI; `native-e2e-runner` checks the runner and the registry without
a TV (`run.py --check` does the same by hand). The client on the TV is the one already staged;
`--stage --allow stage` runs `deploy.py` first, which also stages the managed runtime under
`/var/lib/cleantv/native`.

A case runs one client through the app's jailer for at most 60 s (5 minutes for a settings sweep), as `deploy.py --run` does, one
at a time under a lock folder in `/tmp`. The runner reads the server's port from the TV and never
reads or prints the access token. It does not reboot, deploy or restart the daemon or write a TV
setting, and a navigate-only script is refused when it holds OK, Back, text, a click or a capture.
A case that needs the takeover or a reboot lists it under `requires` and runs only with
`--allow takeover`, `--allow reboot` or `--allow control`; the four flow cases (`E2E-080` to `E2E-083`)
require the takeover, since they switch Home on and off, the two Quick cases that hold the volume
or the brightness (`E2E-091`, `E2E-092`) require `control`, since they change the TV's setting and
put it back, and `E2E-123` requires a reboot.

The api cases (kind `api`, from `E2E-100`) are where a bug found by testing a TV goes, so it is checked on a real TV
with every change: GET requests to the server's own routes, made from the TV under its Node like the flow cases (loopback,
no token), with the reply's fields compared (`expect` a value, `same` two paths of one reply; `rows[id=x].value` picks the
array item whose `id` is `x`; `status` is the HTTP status a reply must have, for one that is not JSON). A read-only case
needs no `--allow`. A case that has to change a setting POSTs, which `--check` accepts only with `requires: ["control"]`,
and it puts the setting back (`E2E-101`, `E2E-102`, `E2E-104` to `E2E-119`). The round-trip cases begin by checking the values they expect to start from and
change nothing on a TV that has others (`E2E-119` expects the test B3's own levels for volume and brightness). The dashboard port change, a reboot and a power-off have no case: the first moves the server under the flow, the other two take the TV away. `keepSession` holds the admin session a reply carries and
`withSession` sends it back, which `E2E-104` uses to unlock; `save {name: "path"}` keeps a field of a reply and a body value `"$name"` is that field in
a later step, which `E2E-113` uses for a saved page's id. A path name picks an array item by any value, dots included (`preload[id=com.webos.app.browser].off`). `E2E-103` is a client run, not an api case, with the same permission:
it presses OK on a number row of the Game settings and goes round its range.
`E2E-120` is a client run that changes the server: a long press on a row of the Apps tab lifts it as a card, Move kind picks the card up,
Down moves it, and Back saves the kinds' order; then it is moved back and saved again. A run case may carry a `before` flow of api steps
(POSTs need `control`), which the runner sends before the client starts, and a `cleanup` flow, which it sends even when the run
failed, so `E2E-120` starts and ends with the kinds in their default order. The script's
`longPress` step is the client's hold of OK and `longBack` its hold of Back (650 ms on a real remote), and a Home checkpoint
reports the client's snapshot: `tab`, `row`, `rowGroup` (the kind of the focused row), `arranging`, `editing` (an app is moved), `appMenu`, `appMenuItem` (`move`, `hide` or `hidden`),
`focusCard` (the id of the focused card) and `rowHead` (the first three card ids of the focused row). `E2E-178` is a client run
that changes the server too: on the Apps tab a long press opens an app's menu, its Hide from Apps item hides the app, and the
grid and the server's `hidden.appsTab` list both lose it while `hidden.app` (Home's row) is left alone; `E2E-182` changes nothing and checks the Back keys (a tap goes back and stops at the
bar, a hold opens the recent apps). `E2E-123` is the reboot case: the one that restarts the TV, run only with `--allow reboot`, which then reads
back what was set (Native Tv Home, the TMDB key, the privacy and screen saver values) once the server has been up for 40 s.

The sweep cases (`E2E-130` to `E2E-149`, and `E2E-146`, `E2E-148`, `E2E-160` to `E2E-166`) walk each group of the TV's own Settings screen with the remote's keys, row by row and page by page, in one client run: on every row the screen calls a switch or a choice the client presses OK, waits for the write to come back, checks the row shows another value, and presses OK until it shows the first one again (a switch in two presses, a choice after one lap of its values; a row that asks to press OK again to confirm, such as switching off a burn-in protection, is confirmed only where the script names it). The script step is `{"sweep": {"skip": [...], "only": [...], "confirm": [...], "act": [...], "maxRows": n, "startAfter": n, "withinMs": n, "press": false}}` (`withinMs` starts no new row after that long, so a run is not cut off with a row in the other state; `act` names action rows that are pressed once, which `E2E-143` and `E2E-144` use for Reset the layout and Cancel a scheduled refresher, the criterion `actedMin` counting them: what they prove is that the press is handled and the app stays up), implemented in `src/platform/row_sweep.hpp`, and the report holds one entry per row for the criterion `{"sweep": {"pressedMin": n}}`, which fails on a pressed row that did not change, did not come back, or whose write did not return. A sweep waits seconds for each write, so its run may last up to 5 minutes, and a long group is cut in slices with `maxRows` and `startAfter`; the client ends the run 1.5 s after the sweep has gone through every row, so `durationMs` is only the most a case may take. It presses the timers and IP control too, each back within seconds. The rows it leaves alone are Power off, Reboot, the installs, Open EZ Adjust and Open In Start (they can change panel calibration), the web dashboard's own switch (it stops the server the TV talks to), and the pixel refresher's rows, which the B3 refuses (`E2E-150`); Native Tv Home's takeover is pressed from the TV by `E2E-147` (two OKs, then read back through the server), each screen saver by its own case (`E2E-160` to `E2E-166`, read back from the server), the service menu lock by `E2E-146`, and Reset the advertising ID and Reset the layout by `E2E-148` and `E2E-143`. The two stabilizers are covered by `E2E-103` and `E2E-131`. A run case may also carry an `after` flow of GET steps, read back through the server once the client has run and judged by `flowOk`. `press: false` only lists the rows, which is how a TV's rows are found before a case is written. The sweeps found three faults that no earlier case reached: the OLED protections read as off for a moment when a client started and the server held that reading for its 30 s cache (see tv-research.md; a sweep then turned the real setting off, which showed as E2E-112 failing at its first step in a full run), and two in the TV app: OK on Privacy's Screen content recognition ended the app (the section heading and the switch shared an id, so the press found the heading and its empty command), and the LG Promotions & Tips Popups row went back to Active because that service takes 12.3 s to switch and a write was given 8 s; a write may now carry its own time limit.

`native-tv/tests/e2e/scripts/dashboard-controls.js` is the same round trip through the browser dashboard, for the controls a person clicks (it is not run by `run.py`, which has no browser): open the TV's dashboard, paste the file into the console, and read `window.__rt` once `__rt.done` is true. It changes each switch, drop-down, slider and colour chip of the Apps, Home screen, Native Tv Home, OLED Care, Screen savers, Game, Privacy, Advanced and Service menu tabs, shows another tab and comes back so the state is read again from the TV, checks the change held, puts the original back the same way and checks that. A run on the B3 changed 90 controls and restored them all with no error message from the page; a switch that hides a tile moves it in the list, so a control is found again by its label, and a group of chips is restored by selecting the original chip. Its recipes cover the Server tab's switches (watch time, daily backup, Prometheus), the MQTT tab's (the icons, a category and an entity, each saved with Save & restart, which waits for the server to restart) and the Tools tab's log viewer switches, whose state belongs to the view and is checked without leaving it; the time server is entered, saved and switched off, and its saved server cleared through the page's own command, because the form cannot save an empty server (Save on an empty field only focuses it), so a server that was switched off stays saved; the experimental tile hiding and Home layout switches are answered yes and switched back, and with the Home layout on, LG's Home screen tiles (HDMI 1 to 4, side icons, quick cards, recommended) are switched one by one. It skips what powers, installs, deletes or restores, the timers, and the experimental Home layout and screen saver switches, and it answers yes only to the OLED protection question; `window.__tabs` and `window.__only` narrow a run.

A client case needs the TV to itself: while someone has the Native Tv app open (launched from LG's Home) every client case ends with "a cleantv-tv is already running on the TV", and a case that ends that way still runs its `cleanup`. A full run on the B3 takes about an hour, three quarters of it the Settings sweeps (each press waits for a real write to the TV, and LG's promotions service alone takes 12 s). `run.py --all --quick` leaves out the sweeps and the client runs over 45 s (76 of the 103 cases, about 15 minutes), which is what a change needs between releases; the full run is for a release.

A result is **pass** when every criterion holds, **floor** when only the interval limits are missed
and the case's `floor` limits (what the platform has been seen to keep) hold, **fail** otherwise,
and **error** when the case could not run. The exit code is 1 for fail or error. The report has
the intervals after the first 1.5 s (the screen loading), the longest draw and vertex counts,
the texture memory, the checkpoints the script took and the size of the capture.

| Id | Case | Screen |
|---|---|---|
| E2E-001 to 003 | Client probe: exit 0, and the forced faults, exit 12 (GL error) and 13 (wrong pixel) | |
| E2E-010 to 014 | Kit gallery: home, apps, live, settings, setup | `kit:` |
| E2E-020 | Splash at 60 fps, the control for the others | `splash` |
| E2E-030, 031 | Home navigation, 17 s and 60 s | `home` |
| E2E-032, 041, 051, 061, 075 | Idle dim after 30 s: the first key only wakes, the next acts | Home, Live, Settings, Catalog, Setup |
| E2E-040 | Live navigation | `live` |
| E2E-050, 052, 053 | Settings: the list, the page, the subsection pills and back (checkpoints on the zone and section); the list of sections; the last row of a page through a refresh (checkpoints on `focusLast`), no OK | `dashboard:apps`, `dashboard`, `dashboard:system` |
| E2E-060 | Catalog navigation, no OK | `catalog` |
| E2E-070 to 074 | Setup welcome, Home Assistant, summary, standby and network pages, Up and Down only (the phone hand-off page is left out: opening it asks the server for a one-time link) | `setup:` |
| E2E-076 | Setup name page on the test B3: the keyboard starts with `B3` and the arrows move over the keys, nothing typed | `setup:name` |
| E2E-077, 078 | First launch from the dashboard tile and from Home opens the setup welcome page (needs a TV whose first-run marker, the empty file `/var/lib/cleantv/.setup-pending`, is present: `--allow fresh`; on a TV that has done setup, create the file, run the two cases with Native Tv Home off, and delete it again) | `dashboard`, `home` |
| E2E-079 | Launch after setup opens the dashboard's own screen | `dashboard` |
| E2E-090 | Quick drawer navigation, no OK | `quick` |
| E2E-091, 092 | Hold Left then Right on the Quick drawer's volume or light: it loads, never moves against the key, ends settled (`control`) | `quick` |
| E2E-093 | Quick drawer closes with Back onto Home | `quick` |
| E2E-100 | Advanced tab's Sound output row is the output the TV is using, not the stored HDMI ARC pick (`api`) | |
| E2E-101 | The Prometheus address opens and closes with its switch, without a restart (`api`, `control`) | |
| E2E-102 | Tile hiding refuses while its experimental switch is off and not once it is on, without a restart (`api`, `control`) | |
| E2E-103 | OK on a number row steps it as a whole number (11, not 11.0) and 21 presses come back to the start (`control`) | `dashboard:game` |
| E2E-104 | The admin PIN gates a risky action until unlocked, refuses a wrong PIN and closes on lock; sets PIN 2468 and removes it (`api`, `control`) | |
| E2E-105 | The Home Assistant settings refuse a URL or a space as the broker and markup as the device name (`api`, `control`) | |
| E2E-106, 107 | LG rows round-trip: the ad switches, sound mode, balance, automatic volume and Bluetooth speaker mode (106); the Game Optimizer rows (107). Each is set, read back from the TV's settings service and put back (`api`, `control`) | |
| E2E-110 to 119 | The rest of the settings, each set through the server, read back and put back: privacy switches and the ad blocker (110); screen saver and brightness (111); OLED protections, screen shift, logo dimming and the service menu lock (112); app preload and saved web pages, with the id the add gives (113); watch time and screen-time limits (114); NTP server (115); a damaged backup refused (116); an SSH key added and removed, the TV's own keys untouched (117); a 22 KB catalogue app installed and uninstalled (118); volume, mute, brightness, picture mode, energy saving and the sleep timer, from the test B3's own levels (119) (`api`, `control`) | |
| E2E-120 | Arranging the kinds on the Apps tab: a long press lifts a row as a card, Move kind and Down move it, Back saves, a second long press, Move kind and Up move it back and Back saves; the order is reset after (`control`, `before`, `cleanup`) | `home` |
| E2E-178 | Hiding an app on the Apps tab: a long press opens its menu, Hide from Apps hides the app, and the grid and the server's `hidden.appsTab` list lose it while Home's `hidden.app` stays as it was; the order and both hidden lists are put back after, on the B3's six hidden apps (`control`, `before`, `cleanup`) | `home` |
| E2E-121, 122 | A TMDB key that is not 32 hex digits (a word, 20 digits, a number) is refused; `kind: title` is no longer a way to open a feed title (`api`, `control`) | |
| E2E-125 | OK on Dark room mode in the TV's Game settings steps it Off, Level 1, Level 2, Off through the server and leaves it off (`control`, `cleanup`) | `dashboard:game` |
| E2E-130 to 149, 160 to 166 | Every switch and choice of the TV's Settings groups, pressed through the TV's own screen and put back: Game (130, 131), OLED Care (132), Screen Saver brightness (133), Privacy (134), System with the timers and IP control (135, 136, 149), Home (137 to 140 and 145: the Apps page lists each app twice, once for Home's row and once for the Apps tab, so the walk is five runs), Apps (141, 142: they need the TV's Apps page to list at least 10 and 9 switches, so a TV with fewer background services listed fails them on the count only); the actions Reset the layout (143), Cancel a scheduled refresher (144) and Reset the advertising ID (148) are pressed once; the service menu lock (146), the Native Tv Home takeover (147) and each of the seven screen savers (160 to 166) are pressed and read back through the server (`control`) | `dashboard:<group>` |
| E2E-182 | Back goes back (Apps to the Home tab, then up to the bar, where it stops) and only a held Back opens the recent apps | `home` |
| E2E-150 | The pixel refresher is refused by the B3 on schedule and on cancel, and stays Idle (`api`, `control`) | |
| E2E-170 to 174 | Found by hand on the B3: Settings has no Home bar (170), Left and Right step a choice row (171, `control`), Back from Live returns to the page it was opened from (172), Live reads twice a second (173), Search comes before Quick settings in the Home bar (174, `control`) | `dashboard:game`, `dashboard:system`, `live`, `home` |
| E2E-175 | The master switch writes all six LG ad and promotion switches on and then off (`api`, `control`) | |
| E2E-176 | The avatar in the Home bar is on the bar's path with one profile and opens Who's watching? | `home` |
| E2E-177 | The colour swatches on Who's watching? set the profile's colour on the server and are put back (`control`) | `home` |
| E2E-179 | The Black screen row of the Screen Saver settings makes it the screen saver in use (`control`, `cleanup`) | `dashboard:saver` |
| E2E-180 | The idle power-off time is saved and read back for each time offered, and 45 minutes is refused (`api`, `control`) | |
| E2E-181 | The Switch off when idle row of the System settings steps through its times and back to Off, pressed through the TV; the other System sweeps skip it (`control`, `cleanup`) | `dashboard:options` |
| E2E-123 | Native Tv Home, the TMDB key, the privacy and screen saver values are as they were after a reboot (`reboot`) | |
| E2E-108, 109 | The Advanced power switches (Quick Boot, Stay connected, Wake-on-LAN, LG logo, standby light, device detection) and the On and Off timers round-trip through `/api/stats` (`api`, `control`) | |

The timing criteria are the target of the client's spec: p50 and p95 of the frame intervals at 60 fps
(17.0 and 16.8 ms), none over 33 ms, at most 40 draws (48 on Home, where every app icon and poster is a picture of its own and so a draw of its own) and 8192 vertices a frame and 64 MB of textures.
On the B3 the splash itself has a p95 near 17 ms, so the floor is 20 ms with a few intervals over 33 ms
(`glClear` blocks for about 21 ms roughly every seven seconds).

## Trying a build on a TV

`native-tv/lifecycle/deploy.sh <tv-ip>` installs the ARM build over ssh (the key and
known-hosts options are set at the top of the script) and restarts the server.
`cleantvctl` loads `/var/lib/cleantv/native.env` before it starts the daemon, one
`NAME=value` per line, so a variable set for a trial survives a restart and a reboot;
without the file nothing changes. `TVWEB_LUNA_SEND` can name a wrapper script that logs
each `luna-send` call and its reply, to see which calls a TV refuses. `cleantvctl stop`
also stops the resident daemon and waits for it, since a new one cannot bind the ports
while the old one holds them.

A comparison on a TV: save the read-only routes of `routes.json` (token as a Bearer
header) before the change and after it, then diff them with the clock-driven fields
dropped. On a B3 (OLED65B3PUA, webOS 10.3.2, firmware 33.31.75) this found the panel
controller's missing `subscribe`, consent flags under `eulaStatus`, `unit: null` on
services without a unit, the settings page's telemetry default and device name,
agreement-described consent flags listed as unknown, `stoppable` on on-demand daemons
and the restart race above. Home Assistant publication is compared by running a bare
MQTT broker on the TV (a test script in Node, which LG ships) and capturing every
PUBLISH, with the default topics, device record, retained clears and select options
in view; a command is carried out by publishing to its `command_topic`.

The B3 run covered, with the daemon as the only server: every read route, a reboot, a
restore of the TV's own backup (nothing changed, no restart) and of one that changed
a setting (the daemon restarted and came back), an MQTT command, an uploaded dummy
package through preview, confirm, install and uninstall, and Home Assistant discovery
against a test broker. The rollback copied the earlier install's `/var/lib/cleantv` and
boot hook back from a tarball taken beforehand and started it; the upgrade ran
`deploy.sh` over that. `scripts/check-drift.py` also checks that `deploy.sh` ships every
file.

## Home Assistant

[`home-assistant.yml`](https://github.com/ihtisham1211/native-tv/blob/main/.github/workflows/home-assistant.yml) builds every discovery config the server can publish and
runs each through Home Assistant's own validation, then checks that the volume
entities are available exactly when the TV lets their volume be changed. Home
Assistant creates no entity for a config it rejects, and says so only in its
own log, which is how Volume and Mute went missing in 0.78.0. It also renders
every template that reads telemetry against the stats each fixture TV reported
and fails on any warning Home Assistant logs: a field missing from the payload
is logged on every message, which was tens of thousands of lines an hour with
a few TVs (#761).

It runs when the server or the check changes, not for documentation, and
weekly, since Home Assistant is not pinned: a release that starts rejecting a
config shows there first.

## The dashboards in a browser

[`dashboards.yml`](https://github.com/ihtisham1211/native-tv/blob/main/.github/workflows/dashboards.yml) starts the daemon against a stand-in `luna-send`, opens every tab of
the web dashboard in a headless browser, and fails on any
script error or failed request, naming the tab. A 404 for an app's icon is
not a failure: it is how the server says an app has none, and the stand-in TV's
installed apps have no icon files. A function a page calls that has gone, or an
element it reaches for that has moved, breaks only when that tab opens, which
no unit test does. It also opens the dashboard in each of its nine languages on a phone, checking that the Server tab is translated, the page does not scroll sideways, the language is sent to the server, the Language list offers every language and Arabic is laid out right to left. It runs when the daemon, the pages or the stand-in TV change.

The browser check also covers the setup demo and its one-time phone form. CSS and JavaScript arrive inline, the setup aliases still work, the retired TV dashboard addresses return 404, and reduced motion and phone handoff are checked in the setup demo.

## Documentation

[`docs.yml`](https://github.com/ihtisham1211/native-tv/blob/main/.github/workflows/docs.yml) builds this site on each pull request that changes it, with every
link and section link checked, and [`docs-publish.yml`](https://github.com/ihtisham1211/native-tv/blob/main/.github/workflows/docs-publish.yml) publishes it when the
change is merged.

## Releases

Pushing a version tag runs [`homebrew-channel.yml`](https://github.com/ihtisham1211/native-tv/blob/main/.github/workflows/homebrew-channel.yml), which builds the `.ipk`
and drafts a release with it and the Homebrew Channel manifest attached; the
manifest records the package's sha256.

To publish one, set `native-tv/VERSION` and merge it, then push the tag `v`
followed by that version from the merge commit (`git tag v<version> <commit>`,
`git push origin v<version>`): the workflow stops when the two differ. When the
run is green, open the draft on the Releases page, check that it lists the `.ipk`
and the `.manifest.json`, write its notes, and publish it with
`gh release edit v<version> --draft=false --latest`. Use `--prerelease` instead of
`--latest` to publish one that is not the latest.

The repository has immutable releases on: once a release is published its assets
and tag are locked, and the tag name cannot be used again even if the release is
deleted. That is why the files are attached to a draft. A draft that is wrong is
deleted with its tag (`gh release delete v<version> --cleanup-tag`) and the tag
pushed again; a published one needs a new version. The update notice in the Server
tab and the Homebrew Channel's listing read `releases/latest/download/<id>.manifest.json`,
so a pre-release reaches only people who install its `.ipk` by hand. The Server
tab's **Install** reads `releases/download/v<version>/<id>.manifest.json` and the
`<id>_<version>_all.ipk` beside it, which `build-ipk.py` writes to the same names:
a release has to keep them, with the manifest's `ipkUrl` the package's file name
and its `ipkHash.sha256` the file's.

A release's notes open with a short summary for people using Native Tv, one
to three plain lines, then a `## Details` heading with the full notes and their
pull requests. The Server tab and TV app
show only the summary, so it leaves out changes to the docs and the code
that people using it would not notice. Releases before 0.91 have no summary,
and show none.

## Running them locally

From the repository root:

```bash
python3 native-tv/build.py --service-only --test
python3 native-tv/build.py --service-only --test --sanitize --out native-tv/build-host-ninja-asan
node native-tv/tests/contract/check-route-manifest.js
python3 native-tv/tests/contract/check-csrf-policy.py
node native-tv/tests/contract/check-test-matrix.js
node native-tv/tests/ui/run.js
for s in check-es5 check-ui-ids check-strings check-screensavers check-drift check-entity-stability check-retired-files; do ./scripts/$s.py || break; done
./scripts/check-entities.py --stats native-tv/tests/fixtures/tv/stats-b8-webos4.json
shellcheck native-tv/lifecycle/deploy.sh native-tv/lifecycle/cleantvctl native-tv/lifecycle/50-cleantv.sh hbc/install.sh scripts/tvstats.sh
```

The builds need what [Contributing](contributing.md#building-and-testing) lists. The `.py` checks use
only Python 3's standard library, the `node` lines need Node, and the last line needs `shellcheck`
(`brew install shellcheck` or `sudo apt install shellcheck`).

The ARM daemon, which `deploy.sh` and the Homebrew package need, is built with
`python3 native-tv/build.py --sdk /path/to/arm-webos-linux-gnueabi_sdk-buildroot --service-only --target cleantv-daemon`.

The dashboard check opens every tab in a headless browser against the daemon, so it needs the host build (`python3 native-tv/build.py --service-only`; `NATIVETV_DAEMON` names another) and Playwright and its browser:

```bash
npm install --no-save playwright && npx playwright install chromium
node scripts/check-dashboards.js
```

With Chrome installed, CI's way skips the Chromium download:
`npm install --no-save playwright-core && BROWSER_CHANNEL=chrome node scripts/check-dashboards.js`.

Scripts that talk to a TV or to GitHub rather than to the tree, and need no change when a release changes: `soak.js` (a soak test against a real TV, with an optional MQTT broker; it carries its own small MQTT client), `footprint.sh` (the daemon's CPU and memory on the TV), `tv-wakeups.sh` (context switches a second for each thread of the daemon, over SSH), `tv-client-run.sh` (a client build that is not installed, run once on the TV with its report and perf summary printed), `tv-memory-soak.sh` (the server's memory, threads and open files over hours, over SSH), `tvmon.py` with `probe_defs.py` and `tvstats.sh` (live SoC and load readings over telnet), and `run-prometheus.sh`.

The Home Assistant check needs Python 3.13 and the `homeassistant` package. CI runs it when
the discovery code changes and weekly, so it is needed locally only for that code:

```bash
pip install homeassistant
./scripts/check-ha-discovery.py
```

The docs site builds with the packages and version ranges `docs.yml` installs; `mkdocs.yml` makes the
build strict, so a broken link fails it:

```bash
pip install 'mkdocs>=1.6,<2' 'mkdocs-material>=9.7,<10' 'markdown-callouts>=0.4,<0.5'
NO_MKDOCS_2_WARNING=1 mkdocs build
```

## Local TV emulation

`scripts/emulate-tv.js` runs the host build of the daemon as on a TV with no Node (`TVWEB_NODE_FREE=1`), on the build's stand-in `luna-send`, a fixed system snapshot and a seeded Native Tv Home. It serves the web dashboard, the TV pages and the API on a computer, for development without a TV; build first with `python3 native-tv/build.py --service-only`.

```bash
node scripts/emulate-tv.js [--port 8080] [--model c2|b8|c3] [--open] [--simulator <app>]
```

`--simulator` opens the TV setup demo in LG's webOS TV Simulator, given the path to its `.app` (1.5.0 tried, LG's webOS 26, webOS 11 as a TV reports it), and closes it with the emulator. The simulator is an Electron app that runs on Apple Silicon. Its virtual remote sends arrow keys, OK and Back to the setup demo. It does not run the daemon, the native client or LG's services: it fakes a few Luna services for web apps, so ACR, TV settings and sam behaviour still need a real TV.

`scripts/simulator-apps/` holds web apps for the simulator's app list: Native Tv, YouTube (`youtube.leanback.v4`), Netflix (`netflix`), Prime Video (`amazon`) and a Web Browser with an address bar. Each opens the service's website, so the simulator, which has no Widevine, shows Netflix and Prime Video but does not play their protected video. Add each folder once in the simulator's app dialog; it keeps the list. Native Tv opened from that list uses port 8080.

The TV app itself, the native client, runs on the computer against the emulator, which is the closest check to a TV without one. Build it without `--service-only` (`python3 native-tv/build.py --out native-tv/build-host-full`, which needs SDL2), then, with the emulator on a port:

```bash
native-tv/build-host-full/cleantv-tv --server http://127.0.0.1:8080 --screen home --windowed
```

The arrow keys, Enter, Esc (Back), F1 (red) and Page Up and Down stand in for the remote. `--screen` takes `home`, `dashboard`, `setup:welcome`, `splash` and `kit:keyboard`; `--script steps.json` plays timed keys; `--capture frame.ppm --duration-ms 9000` saves a frame (`write_png` in `tests/golden/golden.py` turns the last width x height x 3 bytes of the PPM, the raw RGB, into a PNG). It draws through the computer's own GPU, so frame rate, smoothness and colour say nothing about a TV.

The emulated TV has eight apps installed under their webOS ids (YouTube, Netflix, Prime Video, Disney+, Apple TV, Spotify, Plex and the browser), listed in `APPS` in `scripts/emulate-tv.js`. The script writes each one's `appinfo.json` as a TV has it and passes the list to the stand-in `luna-send` (`NATIVETV_FAKE_LUNA_MODE=emulator`); the client takes each brand icon from the pack by id, then by the title in `appinfo.json`. The Home is otherwise empty, with no feed or catalogue: `tests/home_fixture.py` serves those.

## Testing in a webOS OSE virtual machine

webOS Open Source Edition 2.28.0 (the `qemux86-64` devel image of build-webos v2.28.0) runs under QEMU on a Mac. It gives the daemon a real webOS to run on (Luna, systemd, the web runtime) and the native client a real backend, which the emulator above only fakes. It is not a TV: it has no `com.webos.service.tv.*` services, no ACR or EULA files, no Homebrew Channel and no LG apps, and its settings service rejects the consent writes, so LG settings, channels, now-playing and recents are empty. A change that depends on LG's services still needs a TV.

Requirements:

- A Mac with QEMU (`brew install qemu`; 11.1.3 tried). x86-64 runs without acceleration (TCG), so the guest is slow: it boots in about 15 s and has 4 GB of RAM.
- Docker with amd64 containers (Rosetta on Apple Silicon), which builds the x86-64 daemon in Debian bookworm and runs the host tests there.
- For the client window: `brew install cmake ninja sdl2 sdl2_image sdl2_ttf freetype json-c`. The client draws through the Mac's GPU; drawn inside the VM it needs minutes to its first frame, so the VM is its backend only.
- The OSE image from the build-webos v2.28.0 release, set up once with an ssh key and the guest's dropbear socket enabled.
- Python 3.

The scripts that drive it are not in the repository; they live in `~/webos-ose` on the maintainer's Mac. From there, for the tree in `REPO`:

```bash
CPU=Haswell SMP=6 ./run.sh &   # boots the VM; HEADLESS=1 opens no QEMU window
./up.sh                        # waits for ssh, stops the webOS compositor, starts the daemon
REPO=<tree> ./build.sh         # x86-64 daemon and service; the host tests run in the container
./deploy-vm.sh                 # lays /var/lib/cleantv out as deploy.sh does and restarts the daemon
python3 smoke.py               # GETs every parameterless route in contract/routes.json
./tv.sh                        # the TV client in a window on the Mac, the VM as its backend
MAC=1 python3 remote.py        # the on-screen remote at http://127.0.0.1:9000
```

The dashboard is at `http://127.0.0.1:18080` with the token in `~/webos-ose/token` as a Bearer header. `tv.sh` runs `~/webos-ose/client-mac/cleantv-tv`: build the client as under Local TV emulation and copy it there with `native-tv/assets` beside it. The client reaches the daemon through an ssh tunnel on port 18081, so its requests arrive from the guest's own loopback, as on a TV (a plain port forward gets 401).

In the client window the arrow keys, Enter, Esc (Back), F1 (red) and Page Up and Down are the remote. The remote page sends the same keys: with `MAC=1` to the client window, which needs the terminal allowed under System Settings > Privacy & Security > Accessibility (without it System Events refuses with error 1002 and the buttons do nothing); without `MAC=1` to the VM's own screen through the QEMU monitor, for the client running inside the VM.

## Route and Home controller tests

Production route tests require the retired gallery URLs to return 404, and retirement
tests exercise installed-file cleanup.

Native controller/HTTP tests cover source-specific picture queries, fractional
refresh rates and HDR labels, disabled/background/stale reply suppression,
recent snapshot revisions, card/Close/Close-all navigation and failed-close
retry. `tests/smoke/home-extras.json` uses `tests/tv-fixture.js`, a bounded
loopback fixture on the TV. Fixture close actions change only fake app records;
the fixture never calls TV services or writes preferences.
