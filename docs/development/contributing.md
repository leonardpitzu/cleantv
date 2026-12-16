# Contributing

The server is a C++14 daemon in `cleantv/`; no Node runs on the TV, and the
build needs none. The [code map](https://github.com/leonardpitzu/cleantv/blob/main/cleantv/ARCHITECTURE.md#code-map)
and [module boundaries](https://github.com/leonardpitzu/cleantv/blob/main/cleantv/ARCHITECTURE.md#boundaries)
say where a change goes.

## Building and testing

The host build and its tests need a C++14 compiler, CMake, pkg-config, Python 3
(standard library only), json-c and libcurl:

```bash
# macOS, after xcode-select --install
brew install cmake pkgconf json-c
# Debian/Ubuntu
sudo apt install g++ cmake ninja-build pkg-config python3 libjson-c-dev libcurl4-openssl-dev
```

`python3 cleantv/build.py --check` lists what a computer lacks and the command
that installs it. Then:

```bash
python3 cleantv/build.py --test
python3 cleantv/build.py --test --sanitize --out cleantv/build-host-ninja-asan
```

`ninja` and `ccache` are used when installed. `node` runs the TV app's script
tests and the route check; without it those are listed as skipped (CI fails
without it). Code compiles with `-Wall -Wextra -Werror`.

The ARM build, which `deploy.sh` and the Homebrew package need, takes the
webOSbrew SDK ([getting it](../getting-started/install.md#install-from-source)):
`python3 cleantv/build.py --sdk /path/to/arm-webos-linux-gnueabi_sdk-buildroot`.
To check only that a daemon change cross-compiles, add `--target
cleantv-daemon`. The Homebrew package (`scripts/build-ipk.py`) also needs LG's
`ares-package`, which it runs with `npx` unless it is on `PATH`.

[Testing and CI](testing.md) lists every check CI runs.

A new route goes in `cleantv/contract/routes.json` with its owner, auth and
CSRF policy; `check-route-manifest.js` and `check-csrf-policy.py` fail without
it. New logic takes its dependencies as `std::function`s so a test can script
the TV; real TV readings go in `cleantv/tests/fixtures/tv/`.

The TV app (`cleantv/web/ui.html` and `cleantv/web/ui/`) runs in the TV's own
browser and is strict ES5 (`scripts/check-es5.py`).

### CivetWeb

The HTTP server is upstream CivetWeb, a git submodule at
`cleantv/third_party/civetweb` pinned to a release tag; a clone needs
`--recurse-submodules`, or `git submodule update --init` after the fact. When
the weekly check reports a new release, move the pin, build and test, and
update the version in `THIRD-PARTY-NOTICES.md`:

```bash
git -C cleantv/third_party/civetweb fetch --depth 1 origin tag v1.17
git -C cleantv/third_party/civetweb checkout v1.17
git add cleantv/third_party/civetweb
python3 cleantv/build.py --test
```

## Docs move with the change

A change updates the docs that describe it, in the same pull request: [the TV
app](../apps/tv-app.md) for a tab it touches, [what the server changes on the
TV](../administration/tv-changes.md), [testing](testing.md) when tests, scripts
or CI change, and [TV research](tv-research.md) for anything learned about how
LG's software works.

## README and search

`README.md` is what GitHub and search engines show first. A feature or an
integration gets a line in its feature list and in `docs/index.md`; a change to
which TVs are supported updates [tested TVs](../getting-started/tested-tvs.md).
Each docs page has a `description` in its front matter; quote one that
contains a colon, or the front matter is dropped without a warning.

The GitHub description and topics follow the README:

```bash
gh repo edit leonardpitzu/cleantv \
  --description "A small server for rooted LG webOS TVs: blocks firmware updates, ads and tracking, switches off LG background services, and bridges the TV to Home Assistant over MQTT." \
  --homepage https://leonardpitzu.github.io/cleantv/
```

## Pull requests

Open with a plain-language summary of what changes for the people using
cleanTV, then a `## Technical details` section for larger changes. Third
person, short, no process commentary.

Every pull request has a **Testing** section: the TV and webOS version the
change was tried on, what was done and seen, and what was not tested. Names of
webOS versions are as the TV reports them (webOS 4.4, 9, 11); see [tested
TVs](../getting-started/tested-tvs.md#webos-version-numbers).
