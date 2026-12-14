# Working conventions

## Docs move with the change

A change updates the docs that describe it, in the same PR, before it is
pushed:

- CI, tests or `scripts/`: docs/development/testing.md. Its links into
  `.github/workflows/*.yml` name line ranges, so check them whenever a
  workflow changes.
- A TV app tab, a setting label or default, or the webOS versions a feature
  needs: docs/apps/tv-app.md.
- A new feature, an integration, or support for a new TV or webOS version:
  README.md (a bullet under Features that links its docs page, the
  Compatibility table, and the FAQ if people would search for it) and
  docs/index.md. The README is what GitHub and Google show first, so keep its
  opening paragraph and the GitHub description and topics current
  (docs/development/contributing.md#readme-and-search).
- Anything the server changes on the TV: docs/administration/tv-changes.md.
- What contributors must do differently: docs/development/contributing.md.
- A finding about how LG's software works: docs/development/tv-research.md.
- Build, install, update or deploy steps (`build.py` flags, `deploy.sh`,
  `cleantvctl`, the Homebrew package) or a `config.json` key: the install
  steps in README.md, docs/getting-started/install.md (its Configuration
  table) and managing.md, and `config.example.json`. Readers copy these
  commands, so they must work as written.
- A Home Assistant entity or MQTT topic: docs/integrations/ (entity names as
  discovery publishes them and when each is published).

Write what the code does, not what a feature was meant to do: check a flag, a
default, a label or a version against the source before it goes in a page. A
count or a list that several pages repeat (TVs tested, entities, tabs) changes
in all of them: README.md, docs/index.md and the page that holds the data.

The published site is `docs/` and `mkdocs.yml`, built by `mkdocs build
--strict` (docs.yml) and deployed to GitHub Pages when merged. Its look follows
Google's Material 3 (`docs/stylesheets/extra.css`: the palette, rounded shapes
and state layers); keep new content inside Material's components so it
inherits that.

# Code map

The server is one C++14 daemon, `cleantv-daemon`, that runs on the TV as root
beside a small metrics worker, `cleantv-service`. It listens on 127.0.0.1
only. No Node runs on the TV. The TV app is a web page the TV's own browser
shows, so it is strict ES5 (webOS 4's browser).

- `cleantv/src/daemon/main.cpp` - entry point: config, wiring the modules
  together, the MQTT bridge, the state subscriptions, the update blocker's
  timers and the heartbeat.
- `cleantv/src/daemon/http_frontdoor.cpp` - every HTTP route and the loopback
  check; `http_static_assets.cpp` puts `cleantv/web/ui/` back inline into
  `ui.html`.
- `cleantv/src/daemon/` otherwise, one concern each: `update_blocker` (FW
  Block's layers), `adblock_manager` (the hosts table), `services_keeper`
  (background services held off), `devtools_firewall`, `luna` and
  `child_process` (luna-send calls, subscriptions and the spacing of child
  starts), `state_subscriptions` (live state), `stats_collector`
  (`/api/stats`), `mqtt_*` and `ha_*` (the MQTT client, topics, Home Assistant
  discovery and telemetry), `ntp_client`, `syslog_forwarder`.
- `cleantv/src/service/` - the logic the daemon calls, testable without a
  TV: `lg_settings`, `privacy_*`, `adblock*`, `background_services`,
  `config_settings`, `piccap`, `system_metrics`, and the process/system
  metrics worker.
- `cleantv/src/domain/` - `names` (raw TV values as display strings) and
  `say` (server-side messages); `cleantv/src/core/` - JSON and small shared
  helpers.
- `cleantv/web/ui.html` and `cleantv/web/ui/app.{css,js}` - the TV app: four
  tabs (Updates, Privacy, Services, MQTT) on a left rail, driven by the
  remote. `hbc/app/index.html` is the Homebrew Channel app that sets up the
  server and opens it.
- `cleantv/lifecycle/` - `cleantvctl` (start, stop and watchdog on the TV),
  `50-cleantv.sh` (the boot hook), `install-app.sh` and `deploy.sh` (installs
  over ssh; its `FILES` list must name every file the TV needs).
- `hbc/` and `scripts/build-ipk.py` - the Homebrew Channel package.
- `cleantv/` otherwise - `ARCHITECTURE.md` defines module boundaries,
  `tools/runtime_payload.py` stages the runtime and its ABI/hash manifest
  for SSH and Homebrew packages, and `contract/routes.json` lists every route
  and its owner.
- `cleantv/tests/` - C++ unit tests, `daemon_runtime.py` (the daemon against
  a stand-in `luna-send`), `contract/` (route manifest, CSRF policy), `ui/`
  (the TV app's script run on the host) and `fixtures/tv/`, real stats from a
  B8 (webOS 4), a CX (webOS 5), a G4 and a C4 (webOS 9).

Before pushing, run what CI runs: `python3 cleantv/build.py --test` and the
same with `--sanitize --out cleantv/build-host-ninja-asan`; the ARM build
(`build.py --sdk ... --target cleantv-daemon`) when daemon code changed;
`node cleantv/tests/contract/check-route-manifest.js`; `mkdocs build
--strict` when `docs/` or `mkdocs.yml` changed; and `scripts/check-ui-ids.py`,
`check-es5.py`, `check-drift.py`, `check-entity-stability.py` and
`check-entities.py --stats cleantv/tests/fixtures/tv/stats-b8-webos4.json`.

For background, open the doc for the area rather than README.md:
docs/administration/tv-changes.md (what the server changes on the TV),
docs/integrations/home-assistant.md (setup) and
docs/integrations/home-assistant-entities.md (entities),
docs/development/tv-specs/index.md (hardware of the tested TVs),
docs/development/tv-research.md (how LG's software was found to work, to read
before investigating it again and to add findings to),
docs/administration/acr.md and docs/administration/security.md.

# Writing conventions

Applies to commit messages, PR descriptions, release notes, README and docs.

## Keep it short

State what changed and why. Stop. A PR description is usually a paragraph or
two, not a report.

Length should track the size of the change, not the effort behind it. A
one-line fix gets one line.

## PR descriptions: summary first

A PR description must be readable at a glance by someone who has not seen
the code. Open with a plain-language summary of what changes for the people
using cleanTV: short sentences or a few bullets, no file names, function
names or PR numbers. Put the technical detail - the code changes, related PRs,
config keys, what was left out - under a `## Technical details` heading after
it.

A small change can skip the heading: one or two plain sentences are enough.

## Don't narrate the work

No process commentary: what was tried, what was ruled out, what turned out to
be a false alarm. If a check found nothing, that is not a finding worth
writing down.

The exception is a PR's **Testing** section, which docs/development/contributing.md asks
for: the TV and webOS version the change was tried on, what was done and seen,
and what wasn't tested. State them as facts, briefly, not as a story.

Record decisions and their reasons, not the route taken to reach them.

## Third person, always

These are project artefacts, not messages to a reader. Never "you", "your TV",
"as you asked". Write "the TV", "the panel switch".

## No filler structure

Don't add headings, tables or bullet lists to a short change (the
`## Technical details` split above is for larger PRs). Tables are for
genuine matrices - a compatibility list, a unit reference - not for restating
three sentences.

Don't list things that did not change.

## Comments in code

Explain why, where a reader would otherwise wonder or get it wrong: a platform
quirk, a non-obvious ordering constraint, a value that looks wrong but isn't.
Skip comments that restate the code.

Keep the measured facts that justify a decision (an observed value, a version,
a threshold). Drop the story around them.

## webOS versions

Name a webOS version as the TV reports it (`/etc/issue`): webOS
4.4, webOS 9, webOS 10. LG's year names (webOS 22 to 26) are the reported major
version plus 15; give one only in brackets, as "LG's webOS 25", where an owner
would look for it. A TV's model year is not its webOS: the C2 runs 9.2.
docs/getting-started/tested-tvs.md#webos-version-numbers has the table.

## Names in code

Name a function, or anything used beyond a few lines, for what it does:
`readTrimmed`, `sendCommand`, not `rd` or `c`. A name read away from its
definition has to carry the meaning, and an abbreviation is hard to search
for. Short names are fine for locals used within a few lines, and for the
TV app's `q()`.
