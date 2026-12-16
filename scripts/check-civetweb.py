#!/usr/bin/env python3
"""Fails when CivetWeb has a release newer than the tag the submodule at
cleantv/third_party/civetweb is pinned to, so that upstream's fixes are taken
in: move the pin (docs/development/contributing.md#civetweb), build and test."""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = 'https://github.com/civetweb/civetweb.git'
RELEASE = re.compile(r'^v(\d+)\.(\d+)(?:\.(\d+))?$')


def git(*arguments):
    return subprocess.run(['git', *arguments], cwd=ROOT, check=True,
                          capture_output=True, text=True, timeout=60).stdout


def main():
    entry = git('ls-files', '--stage', 'cleantv/third_party/civetweb').split()
    if not entry or entry[0] != '160000':
        sys.exit('cleantv/third_party/civetweb is not a submodule')
    pinned = entry[1]
    commits = {}
    for line in git('ls-remote', '--tags', UPSTREAM).splitlines():
        commit, ref = line.split('\t')
        tag = ref[len('refs/tags/'):]
        # An annotated tag is listed twice; its ^{} line names the commit.
        if tag.endswith('^{}'):
            commits[tag[:-3]] = commit
        else:
            commits.setdefault(tag, commit)
    releases = sorted((tag for tag in commits if RELEASE.match(tag)),
                      key=lambda tag: tuple(int(part or 0) for part in RELEASE.match(tag).groups()))
    if not releases:
        sys.exit('no CivetWeb release tags found at ' + UPSTREAM)
    latest = releases[-1]
    current = next((tag for tag in releases if commits[tag] == pinned), None)
    if commits[latest] == pinned:
        print('CivetWeb is pinned to %s, the latest release' % latest)
        return
    sys.exit('CivetWeb %s is out; the submodule is pinned to %s' % (
        latest, current or 'commit ' + pinned[:10] + ', which is no release'))


if __name__ == '__main__':
    main()
