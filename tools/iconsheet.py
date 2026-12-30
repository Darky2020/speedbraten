#!/usr/bin/env python3
"""Builds the sbui icon sheet: data/p1xbraten/icons.png and src/engine/sbui_icons.h.

Icons are 24x24 stroke outlines, drawn white on transparent at each of SIZES pixels, so the UI
can tint them and draw them unscaled. The header holds the PNG bytes and the icon names in sheet order; sbui decodes
the PNG at startup, so no file ships with the client. Append new icons at the end of ICONS.

Needs rsvg-convert and ImageMagick (brew install librsvg imagemagick). Run from the repo root.
"""
import os
import subprocess
import tempfile

SIZES = [12, 14, 16, 18, 20, 22, 24, 26, 28, 32, 36, 40, 48, 56, 64]
WIDTH = 1024
PAD = 1
SHIELD = 'M12 3l8 3v6c0 5-3.5 8-8 9-4.5-1-8-4-8-9V6z'

ICONS = [
    ('play', '<path d="M7 4l13 8-13 8z" fill="#fff"/>'),
    ('flag', '<path d="M5 21V4M5 4h12l-2.5 4L17 12H5"/>'),
    ('share', '<circle cx="18" cy="5" r="2.5"/><circle cx="6" cy="12" r="2.5"/><circle cx="18" cy="19" r="2.5"/><path d="M8.2 10.8l7.6-4.4M8.2 13.2l7.6 4.4"/>'),
    ('film', '<rect x="3" y="5" width="18" height="14" rx="2"/><path d="M7 5v14M17 5v14M3 9h4M3 15h4M17 9h4M17 15h4"/>'),
    ('trash', '<path d="M4 7h16M9 7V4h6v3M6 7l1 13h10l1-13M10 11v6M14 11v6"/>'),
    ('pencil', '<path d="M4 20l4-1 11-11-3-3L5 16z"/>'),
    ('brush', '<path d="M3 21l7-7M13 4l7 7-6 6-7-7z"/>'),
    ('refresh', '<path d="M20 12a8 8 0 1 1-2.4-5.7M20 4v5h-5"/>'),
    ('x', '<path d="M6 6l12 12M18 6L6 18"/>'),
    ('folder', '<path d="M3 6h6l2 2h10v11H3z"/>'),
    ('search', '<circle cx="11" cy="11" r="7"/><path d="M20 20l-4-4"/>'),
    ('person', '<circle cx="12" cy="8" r="4"/><path d="M4 21c1-5 15-5 16 0"/>'),
    ('skull', '<circle cx="12" cy="10" r="7"/><path d="M9 21v-4M15 21v-4M9 10h.01M15 10h.01"/>'),
    ('stopwatch', '<circle cx="12" cy="13" r="8"/><path d="M12 13V9M10 2h4M12 2v3"/>'),
    ('calendar', '<rect x="3" y="5" width="18" height="16" rx="2"/><path d="M3 10h18M8 3v4M16 3v4"/>'),
    ('map', '<path d="M3 6l6-2 6 2 6-2v14l-6 2-6-2-6 2z"/><path d="M9 4v14M15 6v14"/>'),
    ('pad', '<rect x="2" y="7" width="20" height="11" rx="5"/><path d="M7 10.5v3M5.5 12h3M16 11h.01M18 13h.01"/>'),
    ('clock', '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3 2"/>'),
    ('disk', '<rect x="4" y="3" width="16" height="18" rx="2"/><path d="M8 3v5h8V3M8 21v-6h8v6"/>'),
    ('trophy', '<path d="M8 4h8v5a4 4 0 0 1-8 0zM8 6H4.5a3 3 0 0 0 3.5 4M16 6h3.5a3 3 0 0 1-3.5 4M12 13v4M8 21h8M10 17h4v4"/>'),
    ('lock', '<rect x="5" y="11" width="14" height="10" rx="2"/><path d="M8 11V7a4 4 0 0 1 8 0v4"/>'),
    ('scissors', '<circle cx="6" cy="6" r="2.5"/><circle cx="6" cy="18" r="2.5"/><path d="M8 7.5L20 17M8 16.5L20 7"/>'),
    ('wand', '<path d="M4 20L15 9M15 3v3M18 6h3M19 3l-1.5 1.5"/>'),
    ('shieldok', f'<path d="{SHIELD}"/><path d="M8.5 12l2.5 2.5 4.5-5"/>'),
    ('shieldno', f'<path d="{SHIELD}"/><path d="M9.5 9.5l5 5M14.5 9.5l-5 5"/>'),
    ('shieldq', f'<path d="{SHIELD}"/><path d="M9 12h6"/>'),
    ('xcircle', '<circle cx="12" cy="12" r="9"/><path d="M9 9l6 6M15 9l-6 6"/>'),
    ('check', '<circle cx="12" cy="12" r="9"/><path d="M8 12l3 3 5-6"/>'),
    ('star', '<path d="M12 3l2.7 5.6 6.1.9-4.4 4.3 1 6.1L12 17l-5.4 2.9 1-6.1L3.2 9.5l6.1-.9z"/>'),
    ('sort', '<path d="M7 4v16M4 17l3 3 3-3M17 20V4M14 7l3-3 3 3"/>'),
    ('tag', '<path d="M3 12V4h8l10 10-8 8z"/><circle cx="7.5" cy="8.5" r="1.5"/>'),
    ('ghost', '<path d="M5 21V10a7 7 0 0 1 14 0v11l-2.5-2-2.3 2-2.2-2-2.2 2-2.3-2z"/>'),
    ('chevronleft', '<path d="M15 5l-7 7 7 7"/>'),
    ('chevronright', '<path d="M9 5l7 7-7 7"/>'),
    ('warning', '<path d="M12 3l10 18H2z"/><path d="M12 10v5M12 18h.01"/>'),
    ('chevronup', '<path d="M5 15l7-7 7 7"/>'),
    ('chevrondown', '<path d="M5 9l7 7 7-7"/>'),
    ('plus', '<path d="M12 5v14M5 12h14"/>'),
    ('copy', '<rect x="9" y="9" width="12" height="12" rx="2"/><path d="M15 9V5a2 2 0 0 0-2-2H5a2 2 0 0 0-2 2v8a2 2 0 0 0 2 2h4"/>'),
]


def main():
    # every icon drawn at each size, so the UI can draw it pixel for pixel at the size nearest to what it needs
    cells, pos = [], {}
    x = y = rowh = 0
    for size in SIZES:
        for i, (_, body) in enumerate(ICONS):
            if x + size + 2*PAD > WIDTH:
                x, y, rowh = 0, y + rowh, 0
            ox, oy = x + PAD, y + PAD
            pos[(size, i)] = (ox, oy)
            cells.append(f'<g transform="translate({ox} {oy}) scale({size/24})">{body}</g>')
            x += size + 2*PAD
            rowh = max(rowh, size + 2*PAD)
    height = 1
    while height < y + rowh:
        height *= 2
    svg = (f'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{height}" viewBox="0 0 {WIDTH} {height}">'
           f'<g fill="none" stroke="#fff" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">{"".join(cells)}</g></svg>')
    out = 'data/p1xbraten/icons.png'
    with tempfile.TemporaryDirectory() as tmp:
        raw = os.path.join(tmp, 'raw.png')
        open(os.path.join(tmp, 'icons.svg'), 'w').write(svg)
        subprocess.run(['rsvg-convert', '-w', str(WIDTH), '-h', str(height), '-o', raw, os.path.join(tmp, 'icons.svg')], check=True)
        # white everywhere, alpha carries the shape: filtered edges then blend to white, not black
        subprocess.run(['magick', raw, '-channel', 'RGB', '-evaluate', 'set', '100%', '+channel',
                        '-strip', '-define', 'png:compression-level=9', 'PNG32:' + out], check=True)
    data = open(out, 'rb').read()
    lines = ['// generated by tools/iconsheet.py from data/p1xbraten/icons.png: do not edit',
             f'static const int SBICON_SHEETW = {WIDTH}, SBICON_SHEETH = {height}, SBICON_NUMSIZES = {len(SIZES)}, SBICON_NUM = {len(ICONS)};',
             'static const int sbiconsizes[SBICON_NUMSIZES] = { ' + ', '.join(map(str, SIZES)) + ' };',
             'static const char * const sbiconnames[SBICON_NUM] = {']
    lines += [f'    "{n}",' for n, _ in ICONS]
    lines += ['};', '// top left of icon i drawn at sbiconsizes[s]: sbiconpos[s][i]',
              'static const short sbiconpos[SBICON_NUMSIZES][SBICON_NUM][2] = {']
    for size in SIZES:
        lines.append('    { ' + ', '.join('{ %d, %d }' % pos[(size, i)] for i in range(len(ICONS))) + ' },')
    lines += ['};', f'static const unsigned char sbiconpng[{len(data)}] = {{']
    for i in range(0, len(data), 16):
        lines.append('    ' + ', '.join('0x%02x' % b for b in data[i:i+16]) + ',')
    lines.append('};')
    open('src/engine/sbui_icons.h', 'w').write('\n'.join(lines) + '\n')
    print(f'{len(ICONS)} icons x {len(SIZES)} sizes, {WIDTH}x{height}, {out} {len(data)} bytes, src/engine/sbui_icons.h')


if __name__ == '__main__':
    main()
