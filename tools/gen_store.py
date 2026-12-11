"""Generate Mosaico Ideas store assets for Touchdown!.

    python tools/gen_store.py --font <NotoSansSC-Regular.ttf> [--utils <esp-mosaico-utils>]

Writes store/icon.png (512x512), preview.png (984x480: a live game and the
touchdown celebration, drawn with the device UI's own layout, fonts and
colours) and the prebuilt Idea-grid presentations
store/device/<locale>/{display.json,title.mif,body.mif,icon.png} through
Espressif's shared.ideas generator. That generator shapes text with libraqm;
on Windows (no libraqm) a FreeType-only shaper with kerning is swapped in,
which is exact for the Latin and Chinese text used here.

Requires Pillow and freetype-py. The font must cover the Chinese text; Noto Sans
SC (SIL OFL 1.1, license in store/OFL-NotoSansSC.txt) is used for releases.
"""
import argparse
import math
import random
import sys
from pathlib import Path

import freetype
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
FONTS = ROOT / "components" / "app_ui" / "fonts"

TEXTS = {
    "en": ("Touchdown!",
           "Live NFL scores with a scrolling line of plays. When a team scores, the Mosaico "
           "shouts \"Touchdown!\", buzzes and celebrates in the team's colours, naming the "
           "scorer. Unofficial; long-press for a preview."),
    "zh-CN": ("达阵 Touchdown!",
              "实时 NFL 比分，底部滚动显示每一次进攻。球队达阵时，Mosaico 高喊“Touchdown!”、"
              "振动并以球队颜色庆祝，还会显示得分球员。非官方应用；长按可预览。"),
}

# Colours from components/app_ui (app_ui.c, ui_priv.h, ui_celebrate.c).
BG = (0x0b, 0x12, 0x20)
TEXT = (0xf1, 0xf5, 0xf9)
MUTED = (0x94, 0xa3, 0xb8)
LIVE = (0x22, 0xc5, 0x5e)
DOWN = (0xfa, 0xcc, 0x15)
BALL = (0xc8, 0xa1, 0x65)
TICKER = (0x11, 0x1a, 0x2e)
CONFETTI = [(0xfa, 0xcc, 0x15), (255, 255, 255), (0x22, 0xc5, 0x5e), (0x38, 0xbd, 0xf8),
            (0xf4, 0x72, 0xb6), (0xfb, 0x92, 0x3c)]
AWAY = ("MIN", "Vikings", 17, (0x4f, 0x26, 0x83), (0xff, 0xc6, 0x2f))
HOME = ("NE", "Patriots", 13, (0x00, 0x2a, 0x5c), (0xc6, 0x0c, 0x30))


def font(size, bold=True):
    return ImageFont.truetype(str(FONTS / ("DejaVuSans-Bold.ttf" if bold else "DejaVuSans.ttf")), size)


def text_top_mid(d, cx, y, s, f, fill):
    """LVGL TOP_MID alignment: the label box's top edge at y, centred on cx."""
    w = d.textlength(s, font=f)
    d.text((cx - w / 2, y), s, font=f, fill=fill)


def text_center(d, cx, cy, s, f, fill, spacing=0):
    box = d.multiline_textbbox((0, 0), s, font=f, align="center", spacing=spacing)
    w, h = box[2] - box[0], box[3] - box[1]
    d.multiline_text((cx - w / 2 - box[0], cy - h / 2 - box[1]), s, font=f, fill=fill,
                     align="center", spacing=spacing)


def round_mask(img, radius=60):
    mask = Image.new("L", img.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, img.width - 1, img.height - 1], radius, fill=255)
    out = Image.new("RGB", img.size, (0, 0, 0))
    out.paste(img, (0, 0), mask)
    return out


def football(size, angle):
    w, h = size, int(size * 0.56)
    ball = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(ball)
    d.ellipse([0, 0, w - 1, h - 1], fill=(0x8b, 0x45, 0x13), outline=(0x5a, 0x2d, 0x0c),
              width=max(2, w // 36))
    lw = max(2, w // 22)
    d.rectangle([w * 0.29, h / 2 - lw / 2, w * 0.71, h / 2 + lw / 2], fill="white")
    for i in range(4):
        x = w * 0.36 + i * w * 0.09
        d.rectangle([x - lw / 2, h * 0.36, x + lw / 2, h * 0.64], fill="white")
    return ball.rotate(angle, expand=True, resample=Image.BICUBIC)


def screen_live():
    img = Image.new("RGB", (480, 480), BG)
    d = ImageDraw.Draw(img)
    text_top_mid(d, 240, 30, "LIVE", font(24), LIVE)
    text_top_mid(d, 240, 62, "10:42 - 3rd", font(16, False), MUTED)
    for (abbr, name, score, color, _), cx, has_ball in ((AWAY, 130, True), (HOME, 350, False)):
        d.rounded_rectangle([cx - 75, 108, cx + 75, 118], 5, fill=color)
        text_top_mid(d, cx, 126, abbr, font(44), TEXT)
        text_top_mid(d, cx, 176, name, font(16, False), MUTED)
        text_top_mid(d, cx, 202, str(score), font(84), TEXT)
        if has_ball:
            d.ellipse([cx - 13, 308, cx + 13, 324], fill=BALL)
    text_top_mid(d, 240, 238, "@", font(34), MUTED)
    text_top_mid(d, 240, 344, "2nd & 6 at NE 22", font(22, False), DOWN)
    d.rectangle([0, 400, 479, 445], fill=TICKER)
    d.text((14, 410), "MIN 17 - NE 13  ·  10:42 - 3rd  ·  pass short right for 9 yards",
           font=font(22, False), fill=TEXT)
    return round_mask(img)


def screen_touchdown():
    bg, alt = AWAY[3], AWAY[4]
    img = Image.new("RGB", (480, 480), bg)
    d = ImageDraw.Draw(img)
    for r in (120, 250, 380):
        d.ellipse([240 - r, 240 - r, 240 + r, 240 + r], outline=alt, width=12)
    rng = random.Random(3)
    for i in range(36):
        color = alt if i % 5 == 0 else CONFETTI[i % len(CONFETTI)]
        piece = Image.new("RGBA", (rng.randint(7, 11), rng.randint(12, 18)), color)
        piece = piece.rotate(rng.randint(0, 90), expand=True)
        img.paste(piece, (rng.randint(20, 450), rng.randint(0, 460)), piece)
    ball = football(110, 20)
    img.paste(ball, (300, 30), ball)
    text_center(d, 240, 240 - 42, "TOUCH\nDOWN!!", font(84), (255, 255, 255), spacing=-12)
    text_center(d, 240, 240 + 74, "VIKINGS", font(34), (255, 255, 255))
    text_center(d, 240, 240 + 114, "J.Smith", font(24), (255, 255, 255))
    text_center(d, 240, 240 + 148, "MIN 24 - NE 13", font(16, False), (230, 230, 240))
    return round_mask(img)


def draw_icon(path, size=512):
    """A football over a field-green disc on navy: legible at the grid's 64 px."""
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([0, 0, size - 1, size - 1], size // 5, fill=BG)
    d.ellipse([40, 40, size - 41, size - 41], fill=(0x15, 0x80, 0x3d))
    for y in (150, 256, 362):
        d.line([70, y, size - 70, y], fill=(255, 255, 255, 90), width=6)
    ball = football(400, 32)
    img.paste(ball, ((size - ball.width) // 2, (size - ball.height) // 2), ball)
    img.save(path)


def install_freetype_shaper(ideas_font):
    def _init(self, path, pixels, locale):
        self.face = freetype.Face(str(path))
        self.face.set_pixel_sizes(0, pixels)
        self.pixels, self.locale = pixels, locale
        self.bitmaps = {}
        self.line_height = (self.face.size.height + 63) // 64
        self.ascender = (self.face.size.ascender + 63) // 64

    def _shape(self, text, direction=0):
        """(glyph index, x in 26.6, y, cluster byte offset) per character, left to right."""
        if not text:
            return [], 0, 0
        out, x, prev, offset = [], 0, 0, 0
        for ch in text:
            gid = self.face.get_char_index(ord(ch))
            if not gid:
                raise ValueError(f"The font does not cover {ch!r}")
            if prev:
                x += self.face.get_kerning(prev, gid).x
            out.append((gid, x, 0, offset))
            self.face.load_glyph(gid, freetype.FT_LOAD_DEFAULT)
            x += self.face.glyph.advance.x
            prev, offset = gid, offset + len(ch.encode("utf-8"))
        return out, 0, x

    ideas_font.Font.__init__ = _init
    ideas_font.Font.shape = _shape


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--font", required=True, type=Path)
    ap.add_argument("--utils", type=Path, default=ROOT / ".." / ".." / "submodule" / "esp-mosaico-utils")
    args = ap.parse_args()

    sys.path.insert(0, str(args.utils.resolve()))
    from shared.ideas import font as ideas_font
    from shared.ideas import generate_resources
    install_freetype_shaper(ideas_font)

    store = ROOT / "store"
    store.mkdir(exist_ok=True)
    icon = store / "icon.png"
    draw_icon(icon)
    preview = Image.new("RGB", (984, 480), (0, 0, 0))
    preview.paste(screen_live(), (0, 0))
    preview.paste(screen_touchdown(), (504, 0))
    preview.save(ROOT / "preview.png")
    for locale, (name, desc) in TEXTS.items():
        res = generate_resources(name=name, description=desc, locale=locale, font=args.font, icon=icon)
        d = store / "device" / locale
        d.mkdir(parents=True, exist_ok=True)
        for f in d.iterdir():
            f.unlink()
        for fname, data in res.items():
            (d / fname).write_bytes(data)
        print(locale, {k: len(v) for k, v in res.items()})


if __name__ == "__main__":
    main()
