"""Generate Light Futuristic 24-bit BMP branding assets for Like_En NSIS Installer & Uninstaller."""
import math
import pathlib
from PIL import Image, ImageDraw, ImageFont

OUT_DIR = pathlib.Path(__file__).resolve().parent / "assets"
OUT_DIR.mkdir(parents=True, exist_ok=True)


def load_font(candidates, size):
    for path in candidates:
        p = pathlib.Path(path)
        if p.exists():
            try:
                return ImageFont.truetype(str(p), size)
            except OSError:
                pass
    return ImageFont.load_default()


FONT_BOLD = [
    r"C:\Windows\Fonts\segoeuib.ttf",
    r"C:\Windows\Fonts\msyhbd.ttc",
    r"C:\Windows\Fonts\arialbd.ttf",
]
FONT_REG = [
    r"C:\Windows\Fonts\segoeui.ttf",
    r"C:\Windows\Fonts\msyh.ttc",
    r"C:\Windows\Fonts\arial.ttf",
]
FONT_SEMI = [
    r"C:\Windows\Fonts\seguisb.ttf",
    r"C:\Windows\Fonts\segoeuib.ttf",
    r"C:\Windows\Fonts\msyh.ttc",
]


def lerp(a, b, t):
    return int(round(a + (b - a) * t))


def lerp_rgb(c1, c2, t):
    return (lerp(c1[0], c2[0], t), lerp(c1[1], c2[1], t), lerp(c1[2], c2[2], t))


def draw_vertical_gradient(img, top_rgb, mid_rgb, bot_rgb):
    w, h = img.size
    draw = ImageDraw.Draw(img)
    for y in range(h):
        t = y / max(1, h - 1)
        if t < 0.55:
            col = lerp_rgb(top_rgb, mid_rgb, t / 0.55)
        else:
            col = lerp_rgb(mid_rgb, bot_rgb, (t - 0.55) / 0.45)
        draw.line([(0, y), (w, y)], fill=col)


def draw_soft_glow(base_rgba, cx, cy, radius, rgb, max_alpha):
    overlay = Image.new("RGBA", base_rgba.size, (0, 0, 0, 0))
    px = overlay.load()
    w, h = base_rgba.size
    x0 = max(0, int(cx - radius))
    x1 = min(w, int(cx + radius + 1))
    y0 = max(0, int(cy - radius))
    y1 = min(h, int(cy + radius + 1))
    r2 = float(radius * radius)
    for y in range(y0, y1):
        dy = y - cy
        dy2 = dy * dy
        for x in range(x0, x1):
            dx = x - cx
            d2 = dx * dx + dy2
            if d2 < r2:
                f = 1.0 - math.sqrt(d2) / radius
                a = int(max_alpha * (f * f * f))
                if a > 0:
                    px[x, y] = (rgb[0], rgb[1], rgb[2], a)
    base_rgba.alpha_composite(overlay)


def render_sidebar(mode: str) -> Image.Image:
    # Render at 3x resolution for razor-sharp typography and curves, then downsample to 164x314.
    S = 3
    W, H = 164 * S, 314 * S
    img = Image.new("RGB", (W, H), (245, 249, 255))

    if mode == "install":
        draw_vertical_gradient(img, (246, 251, 255), (231, 243, 255), (214, 234, 254))
        accent_a = (6, 182, 212)    # cyber cyan
        accent_b = (37, 99, 235)    # luminous cobalt
        tag_text = "OFFLINE NEURAL IME"
        sub_line1 = "7-Word Horizon"
        sub_line2 = "EN · JA · KO · FR"
        pill_text = "v0.1.0  LIGHT"
    else:
        draw_vertical_gradient(img, (248, 250, 253), (236, 242, 249), (222, 232, 244))
        accent_a = (14, 165, 233)   # cool frost sky
        accent_b = (71, 85, 105)    # refined titanium slate
        tag_text = "CLEAN REMOVAL"
        sub_line1 = "Safe TSF Handoff"
        sub_line2 = "Zero Residue"
        pill_text = "UNINSTALL"

    rgba = img.convert("RGBA")

    # Ambient futuristic frost glows
    draw_soft_glow(rgba, W * 0.78, H * 0.24, 145 * S, accent_a, 62)
    draw_soft_glow(rgba, W * 0.20, H * 0.72, 130 * S, accent_b, 42)

    # Subtle precision perspective grid & orbital rings
    grid = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    gd = ImageDraw.Draw(grid)
    step = 18 * S
    for x in range(0, W, step):
        gd.line([(x, 0), (x, H)], fill=(accent_b[0], accent_b[1], accent_b[2], 13), width=1)
    for y in range(0, H, step):
        gd.line([(0, y), (W, y)], fill=(accent_b[0], accent_b[1], accent_b[2], 13), width=1)

    # Orbital futuristic arcs in upper-center
    cx, cy = int(W * 0.56), int(H * 0.30)
    for r, alpha, w in [(48 * S, 70, 2), (72 * S, 42, 2), (98 * S, 24, 1)]:
        gd.ellipse([cx - r, cy - r, cx + r, cy + r], outline=(accent_a[0], accent_a[1], accent_a[2], alpha), width=w)

    # Luminous futuristic monogram emblem card (glassmorphic rounded square)
    card_r = 28 * S
    card_box = [cx - card_r, cy - card_r, cx + card_r, cy + card_r]
    gd.rounded_rectangle(card_box, radius=12 * S, fill=(255, 255, 255, 225),
                         outline=(accent_a[0], accent_a[1], accent_a[2], 140), width=2)
    # Inner geometric glyph ("L_" futuristic mark)
    glyph_font = load_font(FONT_BOLD, 24 * S)
    bbox = gd.textbbox((0, 0), "Le", font=glyph_font)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    gd.text((cx - tw / 2 - bbox[0], cy - th / 2 - bbox[1] - 2 * S), "Le",
            font=glyph_font, fill=(15, 23, 42, 255))
    # Tiny cyan pulse underline inside glyph card
    gd.rounded_rectangle([cx - 12 * S, cy + 14 * S, cx + 12 * S, cy + 17 * S],
                         radius=2 * S, fill=(accent_a[0], accent_a[1], accent_a[2], 235))

    # Diagonal technical light trace
    gd.line([(0, int(H * 0.50)), (W, int(H * 0.43))],
            fill=(accent_a[0], accent_a[1], accent_a[2], 65), width=2)

    # Top luminous accent bar
    for x in range(W):
        t = x / max(1, W - 1)
        c = lerp_rgb(accent_a, accent_b, t)
        gd.line([(x, 0), (x, 4 * S)], fill=(c[0], c[1], c[2], 255))

    # Right hairline separator blending cleanly into NSIS white/frost dialog
    gd.line([(W - 2, 0), (W - 2, H)], fill=(195, 217, 242, 255), width=2)

    rgba.alpha_composite(grid)

    # Typography block (lower half, crisp dark slate on light frost)
    d = ImageDraw.Draw(rgba)
    f_title = load_font(FONT_BOLD, 24 * S)
    f_tag = load_font(FONT_SEMI, 8 * S)
    f_sub = load_font(FONT_REG, 10 * S)
    f_pill = load_font(FONT_SEMI, 8 * S)

    left = 18 * S
    d.text((left, int(H * 0.56)), "Like_En", font=f_title, fill=(15, 23, 42, 255))
    # Short accent bar under wordmark
    d.rounded_rectangle([left, int(H * 0.655), left + 34 * S, int(H * 0.665)],
                        radius=2 * S, fill=(accent_a[0], accent_a[1], accent_a[2], 255))
    d.text((left, int(H * 0.69)), tag_text, font=f_tag, fill=(accent_b[0], accent_b[1], accent_b[2], 235))
    d.text((left, int(H * 0.74)), sub_line1, font=f_sub, fill=(51, 65, 85, 240))
    d.text((left, int(H * 0.79)), sub_line2, font=f_sub, fill=(71, 85, 105, 220))

    # Bottom frosted status pill
    pill_y = int(H * 0.875)
    d.rounded_rectangle([left, pill_y, left + 96 * S, pill_y + 20 * S],
                        radius=10 * S, fill=(255, 255, 255, 215),
                        outline=(accent_a[0], accent_a[1], accent_a[2], 125), width=2)
    d.ellipse([left + 8 * S, pill_y + 7 * S, left + 14 * S, pill_y + 13 * S],
              fill=(accent_a[0], accent_a[1], accent_a[2], 255))
    d.text((left + 20 * S, pill_y + 5 * S), pill_text, font=f_pill, fill=(15, 23, 42, 235))

    return rgba.convert("RGB").resize((164, 314), Image.Resampling.LANCZOS)


def render_header(mode: str) -> Image.Image:
    S = 3
    W, H = 150 * S, 57 * S
    img = Image.new("RGB", (W, H), (245, 249, 255))
    draw_vertical_gradient(img, (248, 251, 255), (242, 248, 255), (235, 244, 254))

    accent_a = (6, 182, 212) if mode == "install" else (14, 165, 233)
    accent_b = (37, 99, 235) if mode == "install" else (71, 85, 105)

    rgba = img.convert("RGBA")
    draw_soft_glow(rgba, W * 0.80, H * 0.50, 56 * S, accent_a, 50)

    ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(ov)

    # Top 3px gradient accent
    for x in range(W):
        t = x / max(1, W - 1)
        c = lerp_rgb(accent_a, accent_b, t)
        d.line([(x, 0), (x, 3 * S)], fill=(c[0], c[1], c[2], 255))

    # Subtle orbital curve on right
    cx, cy = int(W * 0.85), int(H * 0.52)
    for r, a in [(22 * S, 65), (34 * S, 35)]:
        d.ellipse([cx - r, cy - r, cx + r, cy + r], outline=(accent_a[0], accent_a[1], accent_a[2], a), width=2)

    # Brand mark + text
    f_brand = load_font(FONT_BOLD, 16 * S)
    f_sub = load_font(FONT_SEMI, 7 * S)
    d.text((16 * S, 13 * S), "Like_En", font=f_brand, fill=(15, 23, 42, 255))
    sub = "AI BILINGUAL IME" if mode == "install" else "CLEAN UNINSTALL"
    d.text((17 * S, 35 * S), sub, font=f_sub, fill=(accent_b[0], accent_b[1], accent_b[2], 220))

    rgba.alpha_composite(ov)
    return rgba.convert("RGB").resize((150, 57), Image.Resampling.LANCZOS)


def main():
    outputs = [
        ("like_en_install_sidebar.bmp", render_sidebar("install")),
        ("like_en_install_header.bmp", render_header("install")),
        ("like_en_uninstall_sidebar.bmp", render_sidebar("uninstall")),
        ("like_en_uninstall_header.bmp", render_header("uninstall")),
    ]
    for name, im in outputs:
        path = OUT_DIR / name
        im.save(path, format="BMP")
        print(f"Wrote {path} ({im.size[0]}x{im.size[1]}, {path.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
