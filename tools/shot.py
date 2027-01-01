#!/usr/bin/env python3
"""shot.py in.ppm out.png: the picture with the frame's measurements beside it (in.ppm.txt, written by graphics.cpp)."""
import os, sys
from PIL import Image, ImageDraw, ImageFont

src, dst = sys.argv[1:3]
im = Image.open(src).convert('RGB')
s = dict(l.rstrip('\n').split('=', 1) for l in open(src + '.txt')) if os.path.exists(src + '.txt') else {}
rows = [('Кадр', s.get('frame')), ('FPS (за 1 с)', s.get('fps')), ('Время кадра', s.get('frame_ms', '?') + ' мс'),
        ('Худший за 1 с', s.get('worst_ms', '?') + ' мс'), ('Вызовов отрисовки', s.get('draws')), ('Память процесса', s.get('memory_mb', '?') + ' МБ'),
        ('Разрешение', '%d×%d' % im.size), ('Сцена', s.get('scene') or 'до загрузки уровня'), ('С запуска', s.get('seconds', '?') + ' с'), ('Устройство', 'Mac')]
W, H = 260, im.height
out = Image.new('RGB', (im.width + W, H), (18, 20, 24))
out.paste(im, (0, 0))
d = ImageDraw.Draw(out)
font = lambda n: ImageFont.truetype('/System/Library/Fonts/Supplemental/Arial.ttf', n)
y = 24
for name, value in rows:
    d.text((im.width + 20, y), name, (140, 146, 156), font(15))
    d.text((im.width + 20, y + 19), str(value), (240, 240, 240), font(23))
    y += 66
out.save(dst)
