#!/usr/bin/env python3
"""
Build the app the Homebrew Channel installs: an .ipk carrying the launch page
and, under payload/, the server (the daemon's runtime and its files), plus the manifest that the Homebrew
Channel's repository points at.

The package is made by LG's own packager, ares-package from @webos-tools/cli:
the repository's checks reject packages that lack the control fields only an
official packager writes (Installed-Size, webOS-Package-Format-Version,
webOS-Packager-Version). This script lays out the app directory and writes
the manifest from what the packager produced.

The files are exactly deploy.sh's FILES, read from deploy.sh so there is
one list. Nothing else goes in - in particular no config.json,
which can hold a broker password.
The ARM daemon runtime is required; --native-build selects its build directory
(cleantv/build-webos by default).

    scripts/build-ipk.py            -> dist/<id>_<version>_all.ipk
                                       dist/<id>.manifest.json

ares-package is found on PATH, named by $ARES_PACKAGE, or run through pinned npx.
"""

import argparse
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NATIVE = os.path.join(ROOT, 'cleantv')
LIFECYCLE = os.path.join(NATIVE, 'lifecycle')
WEB = os.path.join(NATIVE, 'web')
HBC = os.path.join(ROOT, 'hbc')
DIST = os.path.join(ROOT, 'dist')

APPINFO = os.path.join(HBC, 'app', 'appinfo.json')
REPO = 'https://github.com/leonardpitzu/cleantv'
ICON_URI = (REPO.replace('github.com', 'raw.githubusercontent.com') +
            '/main/hbc/app/icon130.png')

EXECUTABLE = re.compile(r'(\.sh$|/cleantvctl$|^cleantvctl$)')


def appinfo():
    with open(APPINFO, encoding='utf-8') as source:
        return json.load(source)


def version():
    with open(os.path.join(NATIVE, 'VERSION'), encoding='utf-8') as source:
        return source.read().strip()


def deploy_files():
    with open(os.path.join(LIFECYCLE, 'deploy.sh'), encoding='utf-8') as source:
        src = source.read()
    m = re.search(r'^FILES="(.*?)"', src, re.M | re.S)
    if not m:
        sys.exit('no FILES list in cleantv/lifecycle/deploy.sh')
    return m.group(1).replace('\\\n', ' ').split()


def put(path, data, mode):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data)
    os.chmod(path, mode)


def read(path):
    with open(path, 'rb') as f:
        return f.read()


# The app's scripts, which ui.html names and the server puts back inline when it
# serves the page (http_static_assets in the daemon). The package carries them
# inline already: the Homebrew Channel's compatibility check reads every .js
# file under the app, and one page in one file is all it needs to read.
UI_SCRIPT = re.compile(r'^assets/ui/[\w-]+\.js$')
UI_SCRIPTS_RUN = re.compile(r'(?:<script src="/assets/ui/[\w-]+\.js"></script>\n)+')


def inline_ui_scripts(html):
    """ui.html with its scripts in place, as the daemon serves it."""
    def run(m):
        names = re.findall(r'ui/[\w-]+\.js', m.group(0))
        return '<script>\n' + ''.join(read(os.path.join(WEB, n)).decode('utf-8')
                                       for n in names) + '</script>\n'
    page, n = UI_SCRIPTS_RUN.subn(run, html.decode('utf-8'))
    if not n:
        sys.exit('assets/ui.html names no scripts to put inline')
    return page.encode('utf-8')


def stage(app, ver, native_build=None):
    """Lay out the app directory ares-package is given."""
    native_build = native_build or os.path.join(ROOT, 'cleantv/build-webos')
    spec = importlib.util.spec_from_file_location('runtime_payload', os.path.join(ROOT, 'cleantv/tools/runtime_payload.py'))
    runtime = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(runtime)
    runtime.stage(native_build, os.path.join(app, 'payload/cleantv/native'))
    info = appinfo()
    info['version'] = ver
    page = read(os.path.join(HBC, 'app', 'index.html')).decode('utf-8')
    for mark in ('@VERSION@', '@PAYLOAD@'):
        if mark not in page:
            sys.exit('hbc/app/index.html has no %s to fill in' % mark)
    page = page.replace('@VERSION@', ver).replace('@PAYLOAD@', 'yes')

    put(os.path.join(app, 'appinfo.json'), json.dumps(info, indent=2).encode(), 0o644)
    put(os.path.join(app, 'index.html'), page.encode('utf-8'), 0o644)
    for icon in (info['icon'], info['largeIcon']):
        put(os.path.join(app, icon), read(os.path.join(HBC, 'app', icon)), 0o644)
    put(os.path.join(app, 'payload', 'install.sh'), read(os.path.join(HBC, 'install.sh')), 0o755)

    payload = [rel for rel in deploy_files() + ['50-cleantv.sh'] if not UI_SCRIPT.match(rel)]
    # The version the Homebrew installer compares with the installed one.
    put(os.path.join(app, 'payload', 'cleantv', 'VERSION'), (ver + '\n').encode(), 0o644)
    for rel in payload:
        if rel == 'assets/ui.html':
            src = os.path.join(WEB, 'ui.html')
        elif rel.startswith('assets/ui/'):
            src = os.path.join(WEB, rel[len('assets/'):])
        elif rel.startswith('assets/'):
            src = os.path.join(NATIVE, rel)
        else:
            src = os.path.join(LIFECYCLE, rel)
        if not os.path.isfile(src):
            sys.exit('deploy.sh lists %s, which does not exist' % rel)
        data = inline_ui_scripts(read(src)) if rel == 'assets/ui.html' else read(src)
        put(os.path.join(app, 'payload', 'cleantv', rel), data,
            0o755 if EXECUTABLE.search(rel) else 0o644)
    return sum(len(names) for _, _, names in os.walk(app))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--native-build', default=os.path.join(ROOT, 'cleantv/build-webos'),
                        help='The ARM daemon build directory (default: cleantv/build-webos)')
    args = parser.parse_args()
    ver = version()
    info = appinfo()
    app_id = info['id']
    ares = os.environ.get('ARES_PACKAGE') or shutil.which('ares-package')
    packager = [ares] if ares else ['npx', '--yes', '--package=@webos-tools/cli@3.2.6', '--', 'ares-package']

    work = os.path.join(DIST, 'stage')
    shutil.rmtree(work, ignore_errors=True)
    app = os.path.join(work, app_id)
    try:
        count = stage(app, ver, args.native_build)
    except (ValueError, OSError) as error:
        parser.error(str(error))

    os.makedirs(DIST, exist_ok=True)
    ipk_name = '%s_%s_all.ipk' % (app_id, ver)
    ipk_path = os.path.join(DIST, ipk_name)
    if os.path.exists(ipk_path):
        os.remove(ipk_path)
    # --no-minify is accepted though not in its help. Minifying would rewrite
    # the files the installer reads, and the TV pages have to stay the ES5 the
    # TV's own browser parses.
    run = subprocess.run([*packager, '--no-minify', '--outdir', DIST, app], capture_output=True, text=True)
    if run.returncode != 0 or not os.path.isfile(ipk_path):
        sys.exit('ares-package failed:\n' + run.stdout + run.stderr)
    shutil.rmtree(work, ignore_errors=True)

    ipk = read(ipk_path)
    # ipkUrl is relative, as the Homebrew Channel's own manifest has it: it is
    # resolved against the manifest's URL, so both sit in the same release.
    manifest = {
        'id': app_id, 'version': ver, 'type': 'web', 'title': info['title'],
        'appDescription': info['appDescription'], 'iconUri': ICON_URI, 'sourceUrl': REPO,
        'rootRequired': True, 'ipkUrl': ipk_name,
        'ipkHash': {'sha256': hashlib.sha256(ipk).hexdigest()},
    }
    with open(os.path.join(DIST, app_id + '.manifest.json'), 'w') as f:
        json.dump(manifest, f, indent=2)
        f.write('\n')

    print('%s  %d files, %d KB' % (ipk_name, count, len(ipk) // 1024))


if __name__ == '__main__':
    main()
