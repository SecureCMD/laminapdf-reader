#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
# Copyright SECURE CODE METADYNAMICS SL
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Writes the app icon for every platform from one drawing.

The icon is three stacked sheets with an L on the front one, drawn on a 100 x 100 grid. This writes:
  - apple/Reader/Assets.xcassets/AppIcon.appiconset: 1024 px light, dark and tinted PNGs (no alpha);
  - android/app/src/main/res: an adaptive icon (vector foreground, background and monochrome layers);
  - build/icons: a 512 px PNG for the Play listing and a scalable SVG.

Needs Pillow for the PNGs (pip install pillow). Run from anywhere: python3 tools/icons/make_icons.py
"""

import json
import os

from PIL import Image, ImageDraw

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))

# Sheets back to front: x, y, width, height, corner radius (100 grid).
SHEETS = [(30, 18, 44, 56, 4), (24, 24, 44, 56, 4), (18, 30, 44, 56, 4)]
# The L: a stroke from (31, 41) down to (31, 71) and across to (53, 71), width 7, round caps and join.
L_POINTS = [(31, 41), (31, 71), (53, 71)]
L_WIDTH = 7

PALETTES = {
    'light': dict(bg='#14335F', sheets=['#3D7BEB', '#8DB2F5', '#FFFFFF'], mark='#1D5BD6'),
    'dark': dict(bg='#0C0F14', sheets=['#24477F', '#3E6DC8', '#77A5FF'], mark='#0C0F14'),
    'tinted': dict(bg='#141922', sheets=['#7E8794', '#BFC5CE', '#FFFFFF'], mark='#141922'),
}

HEADER_XML = '''<?xml version="1.0" encoding="utf-8"?>
<!--
  SPDX-License-Identifier: MPL-2.0
  Copyright SECURE CODE METADYNAMICS SL

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at https://mozilla.org/MPL/2.0/.
-->
'''


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w') as f:
        f.write(text)


def png(palette, size, path):
    """Full-bleed square: the stores and the systems apply their own mask."""
    ss = 4
    k = size * ss / 100.0
    img = Image.new('RGB', (size * ss, size * ss), palette['bg'])
    d = ImageDraw.Draw(img)
    for (x, y, w, h, r), colour in zip(SHEETS, palette['sheets']):
        d.rounded_rectangle([x * k, y * k, (x + w) * k, (y + h) * k], radius=r * k, fill=colour)
    pts = [(x * k, y * k) for x, y in L_POINTS]
    d.line(pts, fill=palette['mark'], width=round(L_WIDTH * k))
    rad = L_WIDTH * k / 2
    for x, y in pts:
        d.ellipse([x - rad, y - rad, x + rad, y + rad], fill=palette['mark'])
    img = img.resize((size, size), Image.LANCZOS)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    img.save(path, optimize=True)


def svg(palette):
    s = '<rect width="100" height="100" fill="%s"/>' % palette['bg']
    for (x, y, w, h, r), colour in zip(SHEETS, palette['sheets']):
        s += '<rect x="%d" y="%d" width="%d" height="%d" rx="%d" fill="%s"/>' % (x, y, w, h, r, colour)
    s += ('<path d="M31 41v30h22" fill="none" stroke="%s" stroke-width="%d" stroke-linecap="round" '
          'stroke-linejoin="round"/>') % (palette['mark'], L_WIDTH)
    return '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">%s</svg>\n' % s


def rect_path(x, y, w, h, r):
    return ('M%g,%g h%g a%g,%g 0 0 1 %g,%g v%g a%g,%g 0 0 1 %g,%g h%g a%g,%g 0 0 1 %g,%g v%g a%g,%g 0 0 1 %g,%g z' %
            (x + r, y, w - 2 * r, r, r, r, r, h - 2 * r, r, r, -r, r, -(w - 2 * r), r, r, -r, -r, -(h - 2 * r), r, r, r, -r))


def l_outline():
    """The L stroke as a closed outline, so it can be cut out of the front sheet."""
    (x0, y0), (x1, y1), (x2, y2) = L_POINTS
    h = L_WIDTH / 2
    return ('M%g,%g a%g,%g 0 0 1 %g,0 V%g H%g a%g,%g 0 0 1 0,%g H%g a%g,%g 0 0 1 %g,%g z' %
            (x0 - h, y0, h, h, 2 * h, y1 - h, x2, h, h, 2 * h, x1, h, h, -h, -h))


def android():
    res = os.path.join(ROOT, 'android', 'app', 'src', 'main', 'res')
    p = PALETTES['light']
    # Adaptive icons are 108 dp with a 66 dp safe circle: the drawing is scaled into it about the grid's centre.
    scale = 0.68
    off = 54 - 50 * scale
    group = '<group android:scaleX="%g" android:scaleY="%g" android:translateX="%g" android:translateY="%g">\n' % (
        scale, scale, off, off)
    fg = ''
    for (x, y, w, h, r), colour in zip(SHEETS, p['sheets']):
        fg += '        <path android:fillColor="%s" android:pathData="%s" />\n' % (colour, rect_path(x, y, w, h, r))
    fg += ('        <path android:pathData="M31,41 V71 H53" android:strokeColor="%s" android:strokeWidth="%d" '
           'android:strokeLineCap="round" android:strokeLineJoin="round" />\n') % (p['mark'], L_WIDTH)
    vec = ('<vector xmlns:android="http://schemas.android.com/apk/res/android"\n'
           '    android:width="108dp" android:height="108dp" android:viewportWidth="108" android:viewportHeight="108">\n'
           '    %s%s    </group>\n</vector>\n')
    write(os.path.join(res, 'drawable', 'ic_launcher_foreground.xml'), HEADER_XML + vec % (group, fg))
    # Monochrome (themed icons, e-paper): one tint, so the sheets differ by opacity and the L is cut out.
    mono = ''
    for (x, y, w, h, r), alpha in zip(SHEETS[:2], (0.45, 0.7)):
        mono += '        <path android:fillColor="#FFFFFF" android:fillAlpha="%g" android:pathData="%s" />\n' % (
            alpha, rect_path(x, y, w, h, r))
    mono += '        <path android:fillColor="#FFFFFF" android:fillType="evenOdd" android:pathData="%s %s" />\n' % (
        rect_path(*SHEETS[2]), l_outline())
    write(os.path.join(res, 'drawable', 'ic_launcher_monochrome.xml'), HEADER_XML + vec % (group, mono))
    write(os.path.join(res, 'values', 'ic_launcher_background.xml'),
          HEADER_XML + '<resources>\n    <color name="ic_launcher_background">%s</color>\n</resources>\n' % p['bg'])
    adaptive = (HEADER_XML + '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
                '    <background android:drawable="@color/ic_launcher_background" />\n'
                '    <foreground android:drawable="@drawable/ic_launcher_foreground" />\n'
                '    <monochrome android:drawable="@drawable/ic_launcher_monochrome" />\n'
                '</adaptive-icon>\n')
    write(os.path.join(res, 'mipmap-anydpi-v26', 'ic_launcher.xml'), adaptive)


def apple():
    dst = os.path.join(ROOT, 'apple', 'Reader', 'Assets.xcassets')
    icon = os.path.join(dst, 'AppIcon.appiconset')
    images = []
    for name in ('light', 'dark', 'tinted'):
        fname = 'icon-%s.png' % name
        png(PALETTES[name], 1024, os.path.join(icon, fname))
        entry = {'filename': fname, 'idiom': 'universal', 'platform': 'ios', 'size': '1024x1024'}
        if name != 'light':
            entry['appearances'] = [{'appearance': 'luminosity', 'value': name}]
        images.append(entry)
    info = {'author': 'xcode', 'version': 1}
    write(os.path.join(dst, 'Contents.json'), json.dumps({'info': info}, indent=2) + '\n')
    write(os.path.join(icon, 'Contents.json'), json.dumps({'images': images, 'info': info}, indent=2) + '\n')


def store():
    out = os.path.join(ROOT, 'build', 'icons')
    png(PALETTES['light'], 512, os.path.join(out, 'play-icon-512.png'))
    write(os.path.join(out, 'icon.svg'), svg(PALETTES['light']))


if __name__ == '__main__':
    android()
    apple()
    store()
