"""Smiley filmstrip for the DRIVE knob: 32 frames of 128x128 stacked down, clean happy face (drive 0) to a red, furious one (drive 100).
usage: make_smiley.py <out.png>"""
import sys, math
from PIL import Image, ImageDraw
N, S, K = 32, 128, 4          # frames, frame size, supersampling
Z = S * K


def lerp(a, b, t): return a + (b - a) * t
def col(t):
    stops = [(0, (245, 255, 0)), (0.45, (255, 200, 0)), (0.75, (255, 110, 20)), (1, (255, 30, 40))]
    for (t0, c0), (t1, c1) in zip(stops, stops[1:]):
        if t <= t1:
            u = (t - t0) / (t1 - t0)
            return tuple(int(lerp(a, b, u)) for a, b in zip(c0, c1))
    return stops[-1][1]


def face(t):
    im = Image.new("RGBA", (Z, Z), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    m, cx, cy, R = 6 * K, Z / 2, Z / 2, Z / 2 - 6 * K
    d.ellipse((m, m, Z - m, Z - m), fill=col(t) + (255,), outline=(0, 0, 0, 255), width=5 * K)
    # eyes: ovals that narrow and tilt into an angry squint
    for side in (-1, 1):
        ex, ey = cx + side * R * 0.36, cy - R * 0.28
        w, h = R * 0.13, R * lerp(0.30, 0.16, t)
        d.ellipse((ex - w, ey - h, ex + w, ey + h), fill=(0, 0, 0, 255))
        if t > 0.3:   # eyebrows slanting down to the nose
            u = (t - 0.3) / 0.7
            x0, x1 = ex - side * R * 0.26, ex + side * R * 0.20
            y_out, y_in = ey - R * 0.30, ey - R * lerp(0.30, 0.10, u)
            d.line((x1, y_out, x0, y_in) if side > 0 else (x1, y_out, x0, y_in), fill=(0, 0, 0, 255), width=int(K * lerp(3, 7, u)))
    # mouth by stage: smile, laughing open grin (rave!), tense flat line, gritted angry frown
    K2 = K
    mw, my = R * 0.58, cy + R * 0.28
    xs = [-1 + 2 * i / 40 for i in range(41)]
    if t < 0.15:
        pts = [(cx + x * mw, my + R * 0.22 * (1 - x * x)) for x in xs]
        d.line(pts, fill=(0, 0, 0, 255), width=7 * K2, joint="curve")
    elif t < 0.5:
        u = min(1.0, (t - 0.15) / 0.15)            # opens up
        top = [(cx + x * mw, my + R * 0.02) for x in xs]
        bot = [(cx + x * mw, my + R * 0.02 + u * R * 0.36 * (1 - x * x)) for x in xs]
        d.polygon(top + bot[::-1], fill=(0, 0, 0, 255))
        if u >= 1.0:   # tongue
            d.chord((cx - mw * 0.40, my + R * 0.20, cx + mw * 0.40, my + R * 0.52), 180, 360, fill=(255, 60, 120, 255))
    elif t < 0.7:
        u = (t - 0.5) / 0.2
        pts = [(cx + x * mw * 0.9, my + R * 0.10 - u * R * 0.06 * (1 - x * x)) for x in xs]
        d.line(pts, fill=(0, 0, 0, 255), width=7 * K2, joint="curve")
    else:
        u = (t - 0.7) / 0.3
        top = [(cx + x * mw, my + R * 0.08 - (0.06 + 0.10 * u) * R * (1 - x * x)) for x in xs]
        bot = [(cx + x * mw, my + R * 0.24 - (0.06 + 0.10 * u) * R * (1 - x * x) * 0.6) for x in xs]
        d.polygon(top + bot[::-1], fill=(0, 0, 0, 255))
        mid = [((a[0] + c[0]) / 2, (a[1] + c[1]) / 2) for a, c in zip(top, bot)]
        inner_t = [(p[0], p[1] + R * 0.03) for p in top]
        inner_b = [(p[0], p[1] - R * 0.03) for p in bot]
        d.polygon(inner_t[3:-3] + inner_b[3:-3][::-1], fill=(255, 255, 255, 255))
        d.line(mid[3:-3], fill=(0, 0, 0, 255), width=2 * K2)
        for i in range(8, 34, 6):
            d.line((top[i][0], top[i][1], bot[i][0], bot[i][1]), fill=(0, 0, 0, 255), width=2 * K2)
    if t > 0.85:   # steam / sweat drops
        u = (t - 0.85) / 0.15
        for side in (-1, 1):
            x, y = cx + side * R * 0.86, cy - R * 0.62
            d.ellipse((x - R * 0.07 * u, y - R * 0.07 * u, x + R * 0.07 * u, y + R * 0.07 * u), fill=(255, 255, 255, 230))
    return im.resize((S, S), Image.LANCZOS)


strip = Image.new("RGBA", (S, S * N), (0, 0, 0, 0))
for i in range(N):
    strip.paste(face(i / (N - 1)), (0, i * S))
strip.save(sys.argv[1])
print("smiley ok")
