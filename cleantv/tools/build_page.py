#!/usr/bin/env python3
"""Build the TV app's page as the daemon serves it: web/ui.html with the
stylesheet and scripts it names under /assets/ui/ inline, gzipped.

Usage: build_page.py OUT    (writes OUT, conventionally assets/ui.html.gz)
"""
import gzip
import os
import re
import sys

WEB = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'web')
STYLESHEET = re.compile(r'<link rel="stylesheet" href="/assets/(ui/[\w.-]+\.css)">\n')
SCRIPTS_RUN = re.compile(r'(?:[ \t]*<script src="/assets/ui/[\w.-]+\.js"></script>\n)+')


def read_part(web, name):
    with open(os.path.join(web, name), encoding='utf-8') as part:
        return part.read()


def assemble(web=WEB):
    """The page with its parts inline, as text."""
    page = read_part(web, 'ui.html')
    page, styles = STYLESHEET.subn(
        lambda m: '<style>\n' + read_part(web, m.group(1)) + '</style>\n', page)

    def scripts(m):
        names = re.findall(r'ui/[\w.-]+\.js', m.group(0))
        return '<script>\n' + '\n;\n'.join(read_part(web, n) for n in names) + '</script>\n'
    page, runs = SCRIPTS_RUN.subn(scripts, page)
    if not styles or not runs or '/assets/' in page:
        raise ValueError('web/ui.html must name its stylesheet and scripts under /assets/ui/')
    return page


def build(web=WEB):
    """The assembled page, gzipped. mtime 0 keeps the bytes the same from build to build."""
    return gzip.compress(assemble(web).encode('utf-8'), compresslevel=9, mtime=0)


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    with open(sys.argv[1], 'wb') as out:
        out.write(build())
