"""Draw the Instant Rave! page backgrounds (1280x628 each, page y 86..714) from the sketch (art/src/boceto.png):
art/bg.png (main), art/bg_lib.png (library), art/bg_keys.png (keyboard).
usage: make_bg.py <vst folder>"""
import sys
from PIL import Image, ImageDraw, ImageFont
D = sys.argv[1]
EN = len(sys.argv) > 2 and sys.argv[2] == "en"   # English screen text (share build)
T = (lambda es, en: en) if EN else (lambda es, en: es)
W, H, YO = 1280, 628, 86
BLACK, PANEL, EDGE = (0, 0, 0), (10, 10, 16), (60, 60, 80)
PINK, GREEN, YELLOW, CYAN, PURPLE, WHITE = (255, 43, 214), (57, 255, 20), (245, 255, 0), (0, 229, 255), (184, 77, 255), (235, 235, 240)
FB = D + "/fonts/TitilliumWeb-Bold.ttf"
font = lambda s: ImageFont.truetype(FB, s)
y = lambda v: v - YO
SK = Image.open(D + "/art/src/boceto.png").convert("RGB")
BANNER = SK.crop((14, 92, 985, 418)).resize((625, 210), Image.LANCZOS)   # without the smiley (it moved to DRIVE)


def box(d, x0, y0, x1, y1, col, width=3, fill=PANEL):
    d.rounded_rectangle((x0, y(y0), x1, y(y1)), 8, fill=fill, outline=col, width=width)


def header(d, x0, y0, x1, title, col, ink=BLACK):
    d.rounded_rectangle((x0, y(y0), x1, y(y0) + 34), 8, fill=col)
    d.rectangle((x0, y(y0) + 20, x1, y(y0) + 34), fill=col)
    d.text((x0 + 16, y(y0) + 17), title, font=font(24), fill=ink, anchor="lm")


def page():
    im = Image.new("RGB", (W, H), BLACK)
    d = ImageDraw.Draw(im)
    box(d, 8, 90, 639, 304, PINK, fill=BLACK)
    im.paste(BANNER, (11, y(93)))
    box(d, 649, 90, 1272, 304, PINK, fill=BLACK)
    d.text((669, y(112)), "SOUND", font=font(22), fill=YELLOW, anchor="lm")
    return im, d


# main page
im, d = page()
box(d, 8, 312, 1272, 474, PINK, fill=BLACK)
KN = (("CUTOFF", PINK), ("ATTACK", CYAN), ("RELEASE", GREEN), ("SPACE", YELLOW), ("TUNE", PURPLE), ("DRIVE", PINK), ("OUTPUT", CYAN))
for i, (name, col) in enumerate(KN):
    cx, cy, r = 96 + i * 181, 366, 47
    d.arc((cx - r, y(cy) - r, cx + r, y(cy) + r), 135, 405, fill=col, width=7)
    d.text((cx, y(420)), name, font=font(24), fill=WHITE, anchor="mm")
box(d, 8, 482, 416, 708, YELLOW)
header(d, 8, 482, 416, T("ACORDE", "CHORD"), YELLOW)
box(d, 426, 482, 846, 708, CYAN)
header(d, 426, 482, 846, T("AJUSTES", "SETTINGS"), CYAN)
d.text((444, y(546)), "Loop", font=font(26), fill=WHITE, anchor="lm")
d.text((444, y(598)), T("Guardar en", "Save to"), font=font(20), fill=WHITE, anchor="lm")
box(d, 856, 482, 1272, 708, PINK)
header(d, 856, 482, 1272, "DRIVE", PINK)
im.save(D + "/art/bg.png")

# library page
im, d = page()
box(d, 8, 312, 1272, 708, GREEN, fill=BLACK)
im.save(D + "/art/bg_lib.png")

# keyboard page
im, d = page()
box(d, 8, 312, 1272, 708, YELLOW, fill=BLACK)
im.save(D + "/art/bg_keys.png")
# layers page (CAPAS)
im, d = page()
for (y0, y1, title, col) in ((312, 504, T("CAPA B", "LAYER B"), PINK), (516, 708, T("CAPA C", "LAYER C"), CYAN)):
    box(d, 8, y0, 1272, y1, col)
    header(d, 8, y0, 1272, title, col)
    ly = y0 + 50
    for x, t in ((70, "ON"), (330, T("SONIDO", "SOUND")), (700, T("NIVEL", "LEVEL")), (820, "PAN"), (940, "TUNE"), (1060, T("NOTA BAJA", "LOW KEY")), (1180, T("NOTA ALTA", "HIGH KEY"))):
        d.text((x, y(ly)), t, font=font(20), fill=WHITE, anchor="mm")
    for i, c in enumerate((GREEN, YELLOW, PURPLE, CYAN, CYAN)):
        cx, cy, r = 700 + i * 120, y0 + 108, 42
        d.arc((cx - r, y(cy) - r, cx + r, y(cy) + r), 135, 405, fill=c, width=6)
im.save(D + "/art/bg_layers.png")

# chopper page
im, d = page()
box(d, 8, 312, 1272, 708, YELLOW)
header(d, 8, 312, 1272, T("CHOPPER  (16 PASOS, SINCRONIZADO AL TEMPO)", "CHOPPER  (16 STEPS, TEMPO SYNCED)"), YELLOW)
for cx, t, c in ((110, "CHOP", YELLOW), (270, "SWING", PINK), (430, "GATE", GREEN)):
    r = 47
    d.arc((cx - r, y(420) - r, cx + r, y(420) + r), 135, 405, fill=c, width=7)
    d.text((cx, y(366)), t, font=font(22), fill=WHITE, anchor="mm")
d.text((598, y(400)), "DIV", font=font(22), fill=WHITE, anchor="rm")
d.text((598, y(470)), T("PATRON", "PATTERN"), font=font(22), fill=WHITE, anchor="rm")
d.text((720, y(509)), T("PASO", "STEP"), font=font(17), fill=WHITE, anchor="mm")
d.text((990, y(509)), T("NIVEL DEL PASO", "STEP LEVEL"), font=font(17), fill=WHITE, anchor="mm")
for cx in (720, 990):
    d.arc((cx - 31, y(545) - 31, cx + 31, y(545) + 31), 135, 405, fill=CYAN, width=5)
im.save(D + "/art/bg_chop.png")
print("bg ok")
