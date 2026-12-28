# Draws the icon: two overlapped lowercase p's, pause for the hole in the back one, play in the front one.
# python3 icon.py <output.ico> [preview.png]
import sys
from PIL import Image, ImageDraw, ImageChops
TOP, BOTTOM = (255, 140, 26), (232, 88, 8)
BACK = (255, 220, 184)
K = 8

def p(S, x, cy, r, w, foot, hole, bars=None):
    """One p as a mask: a stem from x, w wide, and a bowl of radius r on it."""
    m = Image.new('L', (S, S), 0); d = ImageDraw.Draw(m)
    cx = x + r
    d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=255)
    d.rounded_rectangle([x, cy - r, x + w, foot], radius=w * .22, fill=255)
    if hole == 'pause':
        # On small icons the bars sit on whole pixels, or they blur into one.
        left, bar, h = bars
        for x0 in (left, left + 2 * bar):
            d.rectangle([x0, cy - h, x0 + bar - 1, cy + h - 1], fill=0)
    else:
        t = r * hole
        c = cx + t * .12
        d.polygon([(c - t * .62, cy - t), (c + t * 1.05, cy), (c - t * .62, cy + t)], fill=0)
    return m, (cx, cy)

def icon(n):
    S = n * K; u = S / 256
    small = n <= 24
    img = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    tile = Image.new('L', (S, S), 0)
    e = 0 if small else 6 * u
    ImageDraw.Draw(tile).rounded_rectangle([e, e, S - 1 - e, S - 1 - e], radius=(44 if small else 52) * u, fill=255)
    shade = Image.new('RGBA', (S, S)); d = ImageDraw.Draw(shade)
    for y in range(S):
        f = y / S
        d.line([(0, y), (S, y)], fill=tuple(round(a + (b - a) * f) for a, b in zip(TOP, BOTTOM)) + (255,))
    img.paste(shade, (0, 0), tile)
    # back p up and left, front p over it, with a rim of the tile's color between them
    w, g = (30, 8) if small else (28, 8)
    x, cy, r, foot = (120, 118, 60, 236) if small else (120, 122, 58, 232)
    px = max(1, round(n * 12 / 256))
    mid = 80 if small else 81
    left = round((mid / 256 * n) - 1.5 * px) * K if n < 64 else (mid * u - 1.5 * px * K)
    bars = (left, px * K, max(2, round(n * 26 / 256)) * K if n < 64 else 27 * u)
    back, _ = p(S, (14 if small else 20) * u, 98 * u, (60 if small else 60) * u, w * u, (212 if small else 206) * u, 'pause', bars)
    front, _ = p(S, x * u, cy * u, r * u, w * u, foot * u, .56 if small else .5)
    rim = Image.new('L', (S, S), 0); d = ImageDraw.Draw(rim)
    d.ellipse([(x - g) * u, (cy - r - g) * u, (x + 2 * r + g) * u, (cy + r + g) * u], fill=255)
    d.rounded_rectangle([(x - g) * u, (cy - r - g) * u, (x + w + g) * u, (foot + g) * u], radius=w * u * .4, fill=255)
    back = ImageChops.subtract(back, rim)
    img.paste(Image.new('RGBA', (S, S), BACK + (255,)), (0, 0), back)
    img.paste(Image.new('RGBA', (S, S), (255, 255, 255, 255)), (0, 0), front)
    return img.resize((n, n), Image.LANCZOS)

if __name__ == '__main__':
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    pics = [icon(n) for n in sizes]
    pics[-1].save(sys.argv[1], format='ICO', bitmap_format='bmp', sizes=[(n, n) for n in sizes], append_images=pics[:-1])
    if len(sys.argv) > 2:
        sheet = Image.new('RGB', (1000, 420), (245, 245, 245)); d = ImageDraw.Draw(sheet)
        d.rectangle([0, 300, 1000, 420], fill=(32, 32, 32))
        sheet.paste(pics[-1], (20, 20), pics[-1]); x = 300
        for i, q in enumerate(pics[:-1]):
            sheet.paste(q, (x, 40), q); sheet.paste(q, (x, 330), q)
            x += q.width + 16
        for k, q in enumerate(pics[:4]):
            z = q.resize((112, 112), Image.NEAREST); sheet.paste(z, (300 + k * 130, 180), z)
        sheet.save(sys.argv[2])
