#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare vector images from the real handheld renderer without host font dependencies."""
import argparse
import gzip
from html import escape
from pathlib import Path
import re
import subprocess
import tempfile
import zlib
from xml.etree import ElementTree

HERE = Path(__file__).resolve().parent
EXPECTED = HERE / 'expected'
BUILD = HERE.parent / 'build'
OUTPUT = BUILD / 'visual'
SCENES = ('empty', 'long-library', 'no-matches', 'profiles', 'pin', 'save-recovery',
          'install-recovery', 'update-review')
WIDTH = {'top': 400, 'bottom': 320}


def px(value):
    return f'{int(value) / 16:.4f}'.rstrip('0').rstrip('.')


def svg_paint(match):
    # SVG 1.1 tools expect separate opacity attributes instead of CSS hex alpha.
    paint, rgb, alpha = match.groups()
    if alpha == 'ff':
        return f'{paint}="#{rgb}"'
    opacity = 'stop' if paint == 'stop-color' else paint
    return f'{paint}="#{rgb}" {opacity}-opacity="{int(alpha, 16)/255:.4f}"'


def render(key, width, clear, records):
    result = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="240" '
              'font-family="system-ui,sans-serif">',
              f'<rect width="100%" height="100%" fill="#{clear}"/>']
    labels = []
    previous = None
    for i, record in enumerate(records):
        fields, _, label = record.partition('\t')
        kind, *args = fields.split()
        if kind == 'triangle':
            vertices = 'M' + ' '.join(map(px, args[:6])) + 'Z'
            colors = args[6:]
            if len(set(colors)) == 1:
                if previous == colors[0]:
                    # Keep adjacent triangles in one path to avoid hairline seams.
                    result[-1] = result[-1][:-3] + vertices + '"/>'
                else:
                    result.append(f'<path fill="#{colors[0]}" d="{vertices}"/>')
                previous = colors[0]
                continue
            # Approximate the translucent prism rays by their mean color.
            # Keep all vertex colors in the comparison.
            mean = bytes(sum(channel) // 3 for channel in zip(*map(bytes.fromhex, colors))).hex()
            corners = ' '.join(colors)
            result.append(f'<path fill="#{mean}" data-corners="{corners}" d="{vertices}"/>')
        elif kind == 'line':
            x, y, x2, y2, w = map(px, args[:-1])
            result.append(f'<line x1="{x}" y1="{y}" x2="{x2}" y2="{y2}" '
                          f'stroke-width="{w}" stroke="#{args[-1]}"/>')
        else:
            x, y, w, h = map(px, args[:4])
            fill = '#' + args[4]
            if kind == 'gradient':
                result.append(f'<linearGradient id="g{i}" x2="0%" y2="100%">'
                              f'<stop stop-color="{fill}"/><stop offset="1" '
                              f'stop-color="#{args[5]}"/></linearGradient>')
                fill = f'url(#g{i})'
            if kind in ('rect', 'gradient'):
                result.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" fill="{fill}"/>')
            elif kind == 'ellipse':
                result.append(f'<ellipse cx="{x}" cy="{y}" rx="{w}" ry="{h}" fill="{fill}"/>')
            elif kind == 'text':
                left, top, length, height = map(int, args[:4])
                if min(left, top) < 0 or left + length > width * 16 or top + height > 240 * 16:
                    raise ValueError(f'{key} offscreen label {label!r}')
                labels.append(label)
                # The renderer positions a text box by its top edge. SVG uses a baseline.
                font_size = height * 0.8 / 16
                result.append(f'<text x="{x}" y="{top/16+font_size:.4f}" fill="{fill}" '
                              f'font-size="{font_size:.3f}" textLength="{w}" '
                              f'lengthAdjust="spacingAndGlyphs">{escape(label)}</text>')
            else:
                raise ValueError(f'Unsupported draw command {kind}')
        previous = None
    if not labels:
        raise ValueError(f'{key} has no labels')
    if key == 'pin-bottom' and (labels.count('*'), labels.count('_')) != (2, 2):
        raise ValueError('Expected two masked PIN inputs and two empty slots')
    if key == 'long-library-top' and not any(s.startswith('Étoiles') and s.endswith('...') for s in labels):
        raise ValueError('Long UTF-8 title lost or not truncated')
    result.append('</svg>\n')
    image = re.sub(r'(fill|stroke|stop-color)="#([a-f0-9]{6})([a-f0-9]{2})"',
                   svg_paint, '\n'.join(result)).encode('utf-8')
    ElementTree.fromstring(image)
    return image


def capture():
    with tempfile.TemporaryDirectory() as work:
        records = subprocess.check_output([BUILD / 'visual-scenes'], cwd=work, encoding='utf-8')
    images = {}
    scenes = re.split(r'^scene ', records, flags=re.MULTILINE)
    if scenes.pop(0):
        raise ValueError('Unexpected output before first scene')
    for scene in scenes:
        name, *screens = re.split(r'^screen ', scene, flags=re.MULTILINE)
        for screen in screens:
            header, *commands = screen.splitlines()
            side, width, color = header.split()
            key = name.strip() + '-' + side
            if int(width) != WIDTH[side] or key in images:
                raise ValueError(f'Invalid target {header} in {key}')
            images[key] = render(key, int(width), color, commands)
    required = {f'{scene}-{side}' for scene in SCENES for side in WIDTH}
    if set(images) != required:
        raise ValueError(f'Unexpected or missing screens {set(images) ^ required}')
    return images


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--update', action='store_true', help='Replace reviewed baselines')
    update = parser.parse_args().update
    images = capture()
    OUTPUT.mkdir(exist_ok=True)
    if update:
        EXPECTED.mkdir(exist_ok=True)
    extra = {p.with_suffix('').stem for p in EXPECTED.glob('*.svg.gz')} - images.keys()
    changed = []
    missing = set()
    for key, image in images.items():
        (OUTPUT / f'{key}.svg').write_bytes(image)
        baseline = EXPECTED / f'{key}.svg.gz'
        try:
            reference = gzip.decompress(baseline.read_bytes())
        except (FileNotFoundError, gzip.BadGzipFile, EOFError, zlib.error):
            reference = None
        if update:
            if image != reference:
                baseline.write_bytes(gzip.compress(image, mtime=0))
            continue
        if reference is None:
            missing.add(key)
        else:
            (OUTPUT / f'{key}-expected.svg').write_bytes(reference)
        if image != reference:
            changed.append(key)

    gallery = ['<!doctype html><meta charset="utf-8"><title>Aura handheld review</title>',
               '<style>body{background:#24212c;color:#fff;font:16px system-ui;margin:2em}'
               'main,section{display:flex;flex-wrap:wrap;gap:24px}figure{margin:0;text-align:center}'
               'img{display:block;margin:10px auto}h2{font-size:18px}</style>',
               '<h1>Aura handheld review</h1><main>']
    for scene in SCENES:
        compare = any(key.startswith(scene + '-') for key in changed)
        gallery.append(f'<article><h2>{scene}</h2><section>')
        columns = [('', 'Current')]
        if compare:
            columns.append(('-expected', 'Expected'))
        for suffix, title in columns:
            gallery.append(f'<figure><figcaption>{title}</figcaption>')
            for side in WIDTH:
                if suffix and f'{scene}-{side}' in missing:
                    gallery.append(f'<p>Missing or unreadable {side} baseline</p>')
                    continue
                path = OUTPUT / f'{scene}-{side}{suffix}.svg'
                gallery.append(f'<img src="{path.name}" alt="{scene} {side}">')
            gallery.append('</figure>')
        gallery.append('</section></article>')
    (OUTPUT / 'index.html').write_text('\n'.join(gallery) + '</main>\n', encoding='utf-8')
    print(f'Handheld gallery {OUTPUT / "index.html"}')
    if extra or changed:
        raise SystemExit(f'Unexpected baselines {sorted(extra)}, changed or missing {changed}')
    print(f'{len(images)} handheld screens {"updated" if update else "matched"}')


if __name__ == '__main__':
    main()
