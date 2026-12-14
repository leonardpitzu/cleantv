#!/usr/bin/env python3
"""
Check the lists that are maintained by hand against what the code does.

Each fails silently, which is why they are checked rather than remembered:

  * docs/integrations/home-assistant-entities.md is the entity reference, so an entity added to
    the daemon's catalogue, renamed or dropped leaves the table wrong with
    nothing to notice. The entities are read from the discovery golden
    (cleantv/tests/fixtures/ha-golden.json), which the native-ha-golden test
    holds equal to what the daemon publishes.
  * cleantv/lifecycle/deploy.sh copies a hardcoded FILES list. A file added
    to cleantv/web and left out of it is simply never installed.
  * docs/api/apps.json is the Homebrew Channel repository. An app id or title
    that differs from hbc/app/appinfo.json, or a manifestUrl that names
    another file than the one releases carry, leaves the Channel offering
    nothing to install.

    ./scripts/check-drift.py

Exits non-zero if any has fallen out of step.
"""
import json, re, sys, pathlib

root = pathlib.Path(__file__).resolve().parent.parent
doc_path = root / 'docs' / 'integrations' / 'home-assistant-entities.md'
problems = []

# | `sensor` | `sensor.lg_tv_soc_temperature` | SoC Temperature | ... |
ROW = re.compile(r'^\|\s*`(\w+)`\s*\|\s*`(\w+)\.lg_tv_(\w+)`', re.M)
GOLDEN = root / 'cleantv' / 'tests' / 'fixtures' / 'ha-golden.json'
DEPLOY = root / 'cleantv' / 'lifecycle' / 'deploy.sh'
REPOSITORY = root / 'docs' / 'api' / 'apps.json'
APPINFO = root / 'hbc' / 'app' / 'appinfo.json'


def published():
    """Discovery configs published on a fully-capable set with allowPower on."""
    entities = set()
    for entry in json.loads(GOLDEN.read_text(encoding='utf-8'))['discoveryBaseline']:
        m = re.match(r'homeassistant/(\w+)/lg_tv/(\w+)/config$', entry['topic'])
        if m:
            entities.add((m.group(1), m.group(2)))
    return entities


def documented():
    """
    Entities the reference lists, by the id Home Assistant gives them. The
    domain is written twice in each row - its own column and the entity id -
    and a row that disagrees with itself is a copy-and-paste left half-edited.
    """
    rows = ROW.findall(doc_path.read_text(encoding='utf-8'))
    for column, domain, name in rows:
        if column != domain:
            problems.append('%s: %s.lg_tv_%s is in a `%s` row'
                            % (doc_path.relative_to(root), domain, name, column))
    return {(domain, name) for _, domain, name in rows}


def check_entities(in_code, in_doc):
    where = doc_path.relative_to(root)
    for domain, name in sorted(in_code - in_doc):
        problems.append('%s: %s.lg_tv_%s is published but not documented' % (where, domain, name))
    for domain, name in sorted(in_doc - in_code):
        problems.append('%s: documents %s.lg_tv_%s, which is not published' % (where, domain, name))
    if not in_doc:
        problems.append('%s: no entity rows found - has the table changed shape?' % where)


def check_deploy():
    where = str(DEPLOY.relative_to(root))
    deploy = DEPLOY.read_text(encoding='utf-8')
    m = re.search(r'^FILES="(.*?)"', deploy, re.S | re.M)
    if not m:
        problems.append('%s: no FILES list found' % where)
        return set()
    listed = {f for f in m.group(1).replace('\\\n', ' ').split() if f.startswith('assets/')}
    on_disk = set()
    # The TV app is installed from cleantv/web (deploy.sh maps assets/ui*).
    web = root / 'cleantv' / 'web'
    if web.exists():
        for f in web.rglob('*'):
            if f.is_file():
                on_disk.add('assets/' + str(f.relative_to(web)))
    for missing in sorted(on_disk - listed):
        problems.append('%s: %s is not in FILES, so it is never installed' % (where, missing))
    for gone in sorted(listed - on_disk):
        problems.append('%s: FILES lists %s, which does not exist' % (where, gone))
    return on_disk


def check_repository():
    where = str(REPOSITORY.relative_to(root))
    info = json.loads(APPINFO.read_text(encoding='utf-8'))
    packages = json.loads(REPOSITORY.read_text(encoding='utf-8'))['packages']
    if [p['id'] for p in packages] != [info['id']]:
        problems.append('%s: lists %s, not the app %s' % (where, [p['id'] for p in packages], info['id']))
        return
    entry = packages[0]
    if entry['title'] != info['title']:
        problems.append('%s: titles the app %r, appinfo.json %r' % (where, entry['title'], info['title']))
    # The file homebrew-channel.yml attaches to each release.
    want = '/releases/latest/download/%s.manifest.json' % info['id']
    if not entry['manifestUrl'].endswith(want):
        problems.append('%s: manifestUrl does not end in %s' % (where, want))
    if not entry['iconUri'].endswith('/main/hbc/app/' + info['largeIcon']):
        problems.append('%s: iconUri is not hbc/app/%s on main' % (where, info['largeIcon']))


in_code = published()
in_doc = documented()
check_entities(in_code, in_doc)
assets = check_deploy()
check_repository()

for p in problems:
    print(p)
print('%d entities published, %d documented, %d assets in FILES, %d problem%s'
      % (len(in_code), len(in_doc), len(assets), len(problems), '' if len(problems) == 1 else 's'))
sys.exit(1 if problems else 0)
