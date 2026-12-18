"""Generate Light Futuristic multi-resolution icons for Like_En (Bilingual-IME).

Produces Windows-standard hybrid .ico files containing 7 RGBA layers:
  [256 (PNG), 64, 48, 32, 24, 20, 16 (32-bit BGRA DIB + AND mask)]
rendered with 4x supersampling (LANCZOS downscale) and resolution-tuned
geometry/stroke sizing for razor-sharp rendering on both Windows 11 dark
and light taskbars.

Owned outputs:
  - windows/third_party/weasel/resource/weasel.ico
  - windows/third_party/weasel/resource/zh.ico
  - windows/third_party/weasel/resource/en.ico
  - windows/third_party/weasel/resource/reload.ico
  - windows/third_party/weasel/resource/full.ico
  - windows/third_party/weasel/resource/half.ico
  - windows/third_party/weasel/WeaselSetup/WeaselSetup.ico

Optional CLI flag:
  --preview <path.png>  Also render a composite verification sheet showing all
                        icons at 16/24/32/64/128px on dark and light taskbars.
"""

from __future__ import annotations

import argparse
import io
import math
import pathlib
import struct
from typing import Dict, Iterable, List, Sequence, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
WEASEL_RES_DIR = REPO_ROOT / "windows" / "third_party" / "weasel" / "resource"
WEASEL_SETUP_ICO = REPO_ROOT / "windows" / "third_party" / "weasel" / "WeaselSetup" / "WeaselSetup.ico"

ICO_SIZES: Tuple[int, ...] = (256, 64, 48, 32, 24, 20, 16)
SUPERSAMPLE = 4

FONT_ZH_BOLD = [
    r"C:\Windows\Fonts\msyhbd.ttc",
    r"C:\Windows\Fonts\Dengb.ttf",
    r"C:\Windows\Fonts\msyh.ttc",
]
FONT_EN_BOLD = [
    r"C:\Windows\Fonts\segoeuib.ttf",
    r"C:\Windows\Fonts\arialbd.ttf",
    r"C:\Windows\Fonts\msyhbd.ttc",
]
FONT_UI_REG = [
    r"C:\Windows\Fonts\segoeui.ttf",
    r"C:\Windows\Fonts\arial.ttf",
]
FONT_UI_SEMI = [
    r"C:\Windows\Fonts\seguisb.ttf",
    r"C:\Windows\Fonts\segoeuib.ttf",
    r"C:\Windows\Fonts\arialbd.ttf",
]


def load_font(candidates: Sequence[str], size: int) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    for path in candidates:
        p = pathlib.Path(path)
        if p.exists():
            try:
                return ImageFont.truetype(str(p), max(6, int(round(size))))
            except OSError:
                continue
    return ImageFont.load_default()


# ---------------------------------------------------------------------------
# Analytical SDF helpers (smooth superellipse / squircle + glass lighting)
# ---------------------------------------------------------------------------

def _squircle_sdf(xx: np.ndarray, yy: np.ndarray, half_size: float, radius: float) -> np.ndarray:
    """Signed distance to a rounded square / squircle centered at (0, 0).

    Uses a slightly smoother corner curvature blend than a plain circular arc
    for a modern Fluent / Apple squircle silhouette.
    """
    r = min(radius, half_size * 0.95)
    bx = half_size - r
    by = half_size - r
    qx = np.abs(xx) - bx
    qy = np.abs(yy) - by
    # Superellipse corner norm (p=2.35 gives continuous squircle curvature)
    p = 2.35
    ox = np.maximum(qx, 0.0)
    oy = np.maximum(qy, 0.0)
    outside = (ox ** p + oy ** p) ** (1.0 / p)
    inside = np.minimum(np.maximum(qx, qy), 0.0)
    return outside + inside - r


def _smoothstep(edge0: float, edge1: float, x: np.ndarray) -> np.ndarray:
    t = np.clip((x - edge0) / max(1e-6, edge1 - edge0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def _lerp_color_field(
    c_tl: Tuple[int, int, int],
    c_mid: Tuple[int, int, int],
    c_br: Tuple[int, int, int],
    t: np.ndarray,
) -> np.ndarray:
    """3-stop smooth gradient over t in [0, 1], returns (H, W, 3) float32."""
    c0 = np.array(c_tl, dtype=np.float32)
    c1 = np.array(c_mid, dtype=np.float32)
    c2 = np.array(c_br, dtype=np.float32)
    t_clamped = np.clip(t, 0.0, 1.0)[..., None]
    low = t_clamped < 0.5
    u_low = np.clip(t_clamped / 0.5, 0.0, 1.0)
    u_high = np.clip((t_clamped - 0.5) / 0.5, 0.0, 1.0)
    return np.where(low, c0 * (1.0 - u_low) + c1 * u_low, c1 * (1.0 - u_high) + c2 * u_high)


def _squircle_metrics(size: int) -> Tuple[float, float]:
    """Return (margin_px, corner_radius_px) in target-pixel coordinates."""
    if size <= 16:
        return 0.45, 3.6
    if size <= 20:
        return 0.65, 4.6
    if size <= 24:
        return 0.85, 5.5
    if size <= 32:
        return 1.25, 7.4
    if size <= 48:
        return 2.0, 11.2
    if size <= 64:
        return 2.8, 15.0
    return size * 0.048, size * 0.235


def render_cyber_squircle(
    size: int,
    *,
    c_tl: Tuple[int, int, int] = (6, 182, 212),     # #06B6D4 luminous cyan
    c_mid: Tuple[int, int, int] = (2, 132, 199),    # #0284C7 sky cobalt
    c_br: Tuple[int, int, int] = (37, 99, 235),     # #2563EB deep cobalt
    glow_rgb: Tuple[int, int, int] = (125, 243, 255),
    add_subtle_shadow: bool = True,
) -> Image.Image:
    """Render supersampled Light Futuristic cyber-blue glass squircle base."""
    W = size * SUPERSAMPLE
    margin_px, radius_px = _squircle_metrics(size)
    # Reserve tiny bottom shadow breathing room on large icons (>= 48px)
    shadow_pad = (size * 0.022 if (add_subtle_shadow and size >= 48) else 0.0)
    half_size = (size * 0.5 - margin_px - shadow_pad * 0.5) * SUPERSAMPLE
    radius = radius_px * SUPERSAMPLE
    cy_shift = -shadow_pad * 0.45 * SUPERSAMPLE

    coords = np.arange(W, dtype=np.float32) + 0.5
    cx = W * 0.5
    cy = W * 0.5 + cy_shift
    xx, yy = np.meshgrid(coords - cx, coords - cy)

    sdf = _squircle_sdf(xx, yy, half_size, radius)
    aa = max(1.0, SUPERSAMPLE * 0.42)
    alpha = 1.0 - _smoothstep(-aa, aa, sdf)

    # Diagonal gradient from top-left to bottom-right
    span = max(1.0, half_size * 2.0)
    nx = (xx + half_size) / span  # 0..1 left to right
    ny = (yy + half_size) / span  # 0..1 top to bottom
    t_grad = np.clip(0.46 * nx + 0.54 * ny, 0.0, 1.0)
    rgb = _lerp_color_field(c_tl, c_mid, c_br, t_grad)

    # Luminous top-left radial bloom (futuristic backlit glass)
    dx_g = (nx - 0.18) * 1.15
    dy_g = (ny - 0.14) * 1.15
    d_glow = np.sqrt(dx_g * dx_g + dy_g * dy_g)
    bloom = np.clip(1.0 - d_glow / 0.85, 0.0, 1.0) ** 2.2 * 0.24
    glow_col = np.array(glow_rgb, dtype=np.float32)
    rgb = rgb * (1.0 - bloom[..., None]) + glow_col * bloom[..., None]

    # Subtle curved upper-glass sheen (keeps lower half rich & high-contrast)
    sheen_band = np.clip(1.0 - ny / 0.52, 0.0, 1.0) ** 1.8
    sheen_strength = 0.13 if size >= 32 else 0.08
    porcelain = np.array((248.0, 251.0, 255.0), dtype=np.float32)
    rgb = rgb * (1.0 - sheen_band[..., None] * sheen_strength) + porcelain * (sheen_band[..., None] * sheen_strength)

    # Crisp translucent porcelain-white inner glass rim
    rim_w = (1.15 if size <= 24 else max(1.25, size * 0.032)) * SUPERSAMPLE
    inner_rim = _smoothstep(-rim_w * 1.4, -rim_w * 0.25, sdf) * (1.0 - _smoothstep(-aa, aa, sdf))
    # Brighter along top/top-left, softer along bottom-right
    rim_dir = np.clip(1.15 - 0.72 * ny - 0.20 * nx, 0.18, 1.0)
    rim_alpha = (0.42 if size >= 32 else 0.34) * inner_rim * rim_dir
    rgb = rgb * (1.0 - rim_alpha[..., None]) + porcelain * rim_alpha[..., None]

    # Hair-thin outer edge contrast darkening on bottom-right so light taskbars stay razor-crisp
    outer_band = _smoothstep(-aa * 2.4, -aa * 0.3, sdf) * (1.0 - _smoothstep(-aa * 0.3, aa, sdf))
    bottom_weight = np.clip(ny * 0.85 + nx * 0.35 - 0.2, 0.0, 1.0)
    edge_dark = outer_band * bottom_weight * (0.20 if size <= 24 else 0.15)
    deep_navy = np.array((15.0, 38.0, 110.0), dtype=np.float32)
    rgb = rgb * (1.0 - edge_dark[..., None]) + deep_navy * edge_dark[..., None]

    out = np.zeros((W, W, 4), dtype=np.float32)
    out[..., :3] = np.clip(rgb, 0.0, 255.0)
    out[..., 3] = np.clip(alpha * 255.0, 0.0, 255.0)

    # Soft grounded drop shadow for large Explorer / desktop sizes (>= 48px)
    if add_subtle_shadow and size >= 48:
        sh_yy = yy - size * 0.022 * SUPERSAMPLE
        sh_sdf = _squircle_sdf(xx, sh_yy, half_size * 0.99, radius)
        sh_blur = max(2.0, size * 0.030 * SUPERSAMPLE)
        sh_alpha = (1.0 - _smoothstep(-sh_blur * 0.2, sh_blur, sh_sdf)) * 0.22
        sh_rgba = np.zeros((W, W, 4), dtype=np.float32)
        sh_rgba[..., 0] = 12.0
        sh_rgba[..., 1] = 36.0
        sh_rgba[..., 2] = 92.0
        sh_rgba[..., 3] = sh_alpha * 255.0
        base_img = Image.fromarray(np.clip(sh_rgba, 0, 255).astype(np.uint8), "RGBA")
        fg_img = Image.fromarray(np.clip(out, 0, 255).astype(np.uint8), "RGBA")
        base_img.alpha_composite(fg_img)
        return base_img

    return Image.fromarray(np.clip(out, 0, 255).astype(np.uint8), "RGBA")


def render_frosted_pearl_squircle(size: int) -> Image.Image:
    """Render frosted pearl-white / ice-blue squircle with crisp cobalt border (for en.ico).

    Designed for instant 0.1s visual distinction from zh.ico on BOTH dark
    and light Windows 11 taskbars.
    """
    W = size * SUPERSAMPLE
    margin_px, radius_px = _squircle_metrics(size)
    shadow_pad = (size * 0.022 if size >= 48 else 0.0)
    half_size = (size * 0.5 - margin_px - shadow_pad * 0.5) * SUPERSAMPLE
    radius = radius_px * SUPERSAMPLE
    cy_shift = -shadow_pad * 0.45 * SUPERSAMPLE

    coords = np.arange(W, dtype=np.float32) + 0.5
    cx = W * 0.5
    cy = W * 0.5 + cy_shift
    xx, yy = np.meshgrid(coords - cx, coords - cy)

    sdf = _squircle_sdf(xx, yy, half_size, radius)
    aa = max(1.0, SUPERSAMPLE * 0.42)
    alpha = 1.0 - _smoothstep(-aa, aa, sdf)

    span = max(1.0, half_size * 2.0)
    nx = (xx + half_size) / span
    ny = (yy + half_size) / span
    t_grad = np.clip(0.45 * nx + 0.55 * ny, 0.0, 1.0)

    # Frosted porcelain-white to subtle ice-blue fill
    fill_rgb = _lerp_color_field((252, 254, 255), (240, 248, 255), (221, 238, 255), t_grad)

    # Crisp sky-to-cobalt outer border (tuned per size so 16-24px keep generous inner air)
    if size <= 16:
        border_px = 1.05
    elif size <= 20:
        border_px = 1.20
    elif size <= 24:
        border_px = 1.38
    elif size <= 32:
        border_px = 1.65
    else:
        border_px = size * 0.046
    border_w = border_px * SUPERSAMPLE
    border_mask = _smoothstep(-border_w - aa, -border_w + aa, sdf)
    border_rgb = _lerp_color_field((6, 182, 212), (2, 132, 199), (37, 99, 235), t_grad)

    # Subtle inner white specular line just inside the cobalt border (for >= 32px)
    rgb = fill_rgb * (1.0 - border_mask[..., None]) + border_rgb * border_mask[..., None]
    if size >= 32:
        inner_hl = _smoothstep(-border_w - aa * 2.4, -border_w - aa * 0.9, sdf) * (1.0 - border_mask)
        hl_strength = inner_hl * np.clip(1.0 - ny * 0.6, 0.25, 1.0) * 0.65
        white = np.array((255.0, 255.0, 255.0), dtype=np.float32)
        rgb = rgb * (1.0 - hl_strength[..., None]) + white * hl_strength[..., None]

    out = np.zeros((W, W, 4), dtype=np.float32)
    out[..., :3] = np.clip(rgb, 0.0, 255.0)
    out[..., 3] = np.clip(alpha * 255.0, 0.0, 255.0)

    if size >= 48:
        sh_yy = yy - size * 0.022 * SUPERSAMPLE
        sh_sdf = _squircle_sdf(xx, sh_yy, half_size * 0.99, radius)
        sh_blur = max(2.0, size * 0.030 * SUPERSAMPLE)
        sh_alpha = (1.0 - _smoothstep(-sh_blur * 0.2, sh_blur, sh_sdf)) * 0.18
        sh_rgba = np.zeros((W, W, 4), dtype=np.float32)
        sh_rgba[..., 0] = 15.0
        sh_rgba[..., 1] = 45.0
        sh_rgba[..., 2] = 105.0
        sh_rgba[..., 3] = sh_alpha * 255.0
        base_img = Image.fromarray(np.clip(sh_rgba, 0, 255).astype(np.uint8), "RGBA")
        fg_img = Image.fromarray(np.clip(out, 0, 255).astype(np.uint8), "RGBA")
        base_img.alpha_composite(fg_img)
        return base_img

    return Image.fromarray(np.clip(out, 0, 255).astype(np.uint8), "RGBA")


def _composite_with_shadow(
    base: Image.Image,
    glyph_layer: Image.Image,
    size: int,
    shadow_color: Tuple[int, int, int] = (8, 34, 96),
    shadow_opacity: float = 0.28,
) -> Image.Image:
    """Composite a supersampled glyph layer onto base with a subtle crisp drop shadow."""
    if size >= 24:
        W = base.size[0]
        dy = max(1, int(round(size * 0.026 * SUPERSAMPLE)))
        blur_r = max(1.0, size * 0.022 * SUPERSAMPLE)
        alpha_ch = glyph_layer.getchannel("A")
        sh_alpha = alpha_ch.point(lambda a: int(round(a * shadow_opacity)))
        sh = Image.new("RGBA", (W, W), (shadow_color[0], shadow_color[1], shadow_color[2], 0))
        sh.putalpha(sh_alpha)
        sh_shifted = Image.new("RGBA", (W, W), (0, 0, 0, 0))
        sh_shifted.paste(sh, (0, dy))
        sh_shifted = sh_shifted.filter(ImageFilter.GaussianBlur(radius=blur_r))
        # Clip shadow to base alpha so it never bleeds outside the squircle
        base_a = np.asarray(base.getchannel("A"), dtype=np.float32) / 255.0
        sh_arr = np.asarray(sh_shifted, dtype=np.float32)
        sh_arr[..., 3] *= base_a
        base.alpha_composite(Image.fromarray(np.clip(sh_arr, 0, 255).astype(np.uint8), "RGBA"))
    base.alpha_composite(glyph_layer)
    return base


def _downsample(img: Image.Image, size: int) -> Image.Image:
    out = img.resize((size, size), Image.Resampling.LANCZOS)
    # Clean RGB where alpha == 0 to avoid any fringe on legacy icon renderers
    arr = np.asarray(out, dtype=np.uint8).copy()
    zero_mask = arr[..., 3] == 0
    arr[zero_mask, :3] = 0
    return Image.fromarray(arr, "RGBA")


# ---------------------------------------------------------------------------
# Icon 1: weasel.ico & WeaselSetup.ico (Like_En Brand Emblem)
# ---------------------------------------------------------------------------

def render_weasel_icon(size: int) -> Image.Image:
    """Like_En brand emblem: Luminous cyber-blue squircle + geometric 'LE' mark
    with subtle cyan pulse bar and futuristic orbital arc watermark (>=48px)."""
    base = render_cyber_squircle(
        size,
        c_tl=(6, 182, 212),    # #06B6D4
        c_mid=(2, 132, 199),   # #0284C7
        c_br=(37, 99, 235),    # #2563EB
        glow_rgb=(135, 246, 255),
    )
    W = size * SUPERSAMPLE
    cy_shift = (-size * 0.022 * 0.45 * SUPERSAMPLE) if size >= 48 else 0.0

    # Subtle orbital futuristic ring watermark on larger sizes (>= 48px)
    if size >= 48:
        wm = Image.new("RGBA", (W, W), (0, 0, 0, 0))
        wd = ImageDraw.Draw(wm)
        r1 = W * 0.37
        cx_o, cy_o = W * 0.72, W * 0.24 + cy_shift
        wd.ellipse(
            [cx_o - r1, cy_o - r1, cx_o + r1, cy_o + r1],
            outline=(248, 251, 255, 28),
            width=max(2, int(round(W * 0.008))),
        )
        r2 = W * 0.24
        wd.ellipse(
            [cx_o - r2, cy_o - r2, cx_o + r2, cy_o + r2],
            outline=(165, 243, 252, 34),
            width=max(2, int(round(W * 0.006))),
        )
        # Clip watermark strictly inside base squircle alpha
        base_a = np.asarray(base.getchannel("A"), dtype=np.float32) / 255.0
        wm_arr = np.asarray(wm, dtype=np.float32)
        wm_arr[..., 3] *= base_a
        base.alpha_composite(Image.fromarray(np.clip(wm_arr, 0, 255).astype(np.uint8), "RGBA"))

    # Crisp geometric vector "LE" emblem with resolution-tuned stroke weights
    glyph = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    d = ImageDraw.Draw(glyph)

    # Tune proportions per size so 16/20/24px stay bold, open, and pixel-clean
    if size <= 16:
        box_w_frac = 0.62
        box_h_frac = 0.52
        stroke_frac = 0.095
        gap_frac = 0.095
        y_nudge = 0.0
    elif size <= 20:
        box_w_frac = 0.61
        box_h_frac = 0.51
        stroke_frac = 0.094
        gap_frac = 0.092
        y_nudge = 0.0
    elif size <= 24:
        box_w_frac = 0.60
        box_h_frac = 0.49
        stroke_frac = 0.092
        gap_frac = 0.090
        y_nudge = -0.010
    elif size <= 32:
        box_w_frac = 0.58
        box_h_frac = 0.45
        stroke_frac = 0.090
        gap_frac = 0.088
        y_nudge = -0.052
    else:
        box_w_frac = 0.59
        box_h_frac = 0.47
        stroke_frac = 0.092
        gap_frac = 0.088
        y_nudge = -0.046  # balanced room for sleek cyan pulse underscore below LE

    total_w = W * box_w_frac
    total_h = W * box_h_frac
    st = W * stroke_frac
    gap = W * gap_frac
    rad = st * 0.30

    # Split total width between L (44%) and E (56% minus gap)
    l_w = (total_w - gap) * 0.45
    e_w = (total_w - gap) * 0.55

    x0 = (W - total_w) * 0.5
    y0 = (W - total_h) * 0.5 + cy_shift + W * y_nudge
    y1 = y0 + total_h

    # Snap outer coordinates to target pixel grid at tiny sizes (<= 24px) for maximum sharpness
    if size <= 24:
        x0 = round(x0 / SUPERSAMPLE) * SUPERSAMPLE
        y0 = round(y0 / SUPERSAMPLE) * SUPERSAMPLE
        y1 = round(y1 / SUPERSAMPLE) * SUPERSAMPLE
        st = max(SUPERSAMPLE * 1.15, round(st / (SUPERSAMPLE * 0.5)) * (SUPERSAMPLE * 0.5))
        total_w = round(total_w / SUPERSAMPLE) * SUPERSAMPLE
        l_w = (total_w - gap) * 0.45
        e_w = (total_w - gap) * 0.55

    white = (255, 255, 255, 255)
    ice_cyan = (165, 243, 252, 255)  # #A5F3FC luminous accent

    # --- Geometric "L" ---
    d.rounded_rectangle([x0, y0, x0 + st, y1], radius=rad, fill=white)
    d.rounded_rectangle([x0, y1 - st, x0 + l_w, y1], radius=rad, fill=white)

    # --- Futuristic Geometric "E" ---
    ex0 = x0 + l_w + gap
    if size <= 24:
        ex0 = round(ex0 / SUPERSAMPLE) * SUPERSAMPLE
    ex1 = ex0 + e_w
    d.rounded_rectangle([ex0, y0, ex0 + st, y1], radius=rad, fill=white)
    d.rounded_rectangle([ex0, y0, ex1, y0 + st], radius=rad, fill=white)
    d.rounded_rectangle([ex0, y1 - st, ex1, y1], radius=rad, fill=white)
    mid_y0 = (y0 + y1 - st) * 0.5
    mid_y1 = mid_y0 + st
    mid_end = ex0 + e_w * 0.88
    mid_col = ice_cyan if size >= 32 else white
    d.rounded_rectangle([ex0 + st * 0.25, mid_y0, mid_end, mid_y1], radius=rad, fill=mid_col)
    d.rectangle([ex0, mid_y0, ex0 + st, mid_y1], fill=white)

    # Sleek luminous cyan underscore bar (brand signature of "Like_En") on sizes >= 32px
    if size >= 32:
        bar_h = max(SUPERSAMPLE * 1.35, W * 0.042)
        bar_y0 = y1 + W * 0.068
        bar_y1 = bar_y0 + bar_h
        bar_x0 = x0 + total_w * 0.14
        bar_x1 = x0 + total_w * 0.86
        d.rounded_rectangle([bar_x0, bar_y0, bar_x1, bar_y1], radius=bar_h * 0.5, fill=ice_cyan)

    base = _composite_with_shadow(base, glyph, size, shadow_opacity=0.26)
    return _downsample(base, size)


# ---------------------------------------------------------------------------
# Icon 2: zh.ico (Taskbar Chinese input mode — Crisp bold white "中")
# ---------------------------------------------------------------------------

def _render_centered_text_layer(
    W: int,
    text: str,
    font_candidates: Sequence[str],
    font_size: int,
    fill: Tuple[int, int, int, int],
    cy_shift: float = 0.0,
    y_optical_frac: float = 0.0,
    stroke_width: int = 0,
    letter_spacing_px: float = 0.0,
) -> Image.Image:
    """Render text centered optically by its exact ink bounding box."""
    layer = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    font = load_font(font_candidates, font_size)

    # Render onto a generous temp canvas first so we measure true ink bounds
    tmp = Image.new("RGBA", (W * 2, W * 2), (0, 0, 0, 0))
    td = ImageDraw.Draw(tmp)
    ox, oy = W * 0.5, W * 0.5

    if letter_spacing_px == 0.0 or len(text) <= 1:
        td.text(
            (ox, oy),
            text,
            font=font,
            fill=fill,
            stroke_width=stroke_width,
            stroke_fill=fill if stroke_width > 0 else None,
        )
    else:
        cursor_x = ox
        for ch in text:
            td.text(
                (cursor_x, oy),
                ch,
                font=font,
                fill=fill,
                stroke_width=stroke_width,
                stroke_fill=fill if stroke_width > 0 else None,
            )
            adv = td.textlength(ch, font=font)
            cursor_x += adv + letter_spacing_px

    bbox = tmp.getbbox()
    if bbox is None:
        return layer
    crop = tmp.crop(bbox)
    cw, ch = crop.size
    paste_x = int(round((W - cw) * 0.5))
    paste_y = int(round((W - ch) * 0.5 + cy_shift + W * y_optical_frac))
    layer.alpha_composite(crop, (paste_x, paste_y))
    return layer


def render_zh_icon(size: int) -> Image.Image:
    """Taskbar Chinese input mode: Luminous sky-cobalt squircle + razor-sharp white '中'."""
    base = render_cyber_squircle(
        size,
        c_tl=(14, 165, 233),   # #0EA5E9 vibrant sky cyan
        c_mid=(2, 132, 199),   # #0284C7 sky cobalt
        c_br=(37, 99, 235),    # #2563EB deep cobalt
        glow_rgb=(125, 235, 255),
    )
    W = size * SUPERSAMPLE
    cy_shift = (-size * 0.022 * 0.45 * SUPERSAMPLE) if size >= 48 else 0.0

    # Resolution-tuned font scale with generous optical padding (msyhbd is already crisp & bold)
    if size <= 16:
        font_scale = 0.67
        stroke_w = 0
    elif size <= 20:
        font_scale = 0.66
        stroke_w = 0
    elif size <= 24:
        font_scale = 0.66
        stroke_w = 0
    elif size <= 32:
        font_scale = 0.64
        stroke_w = 0
    else:
        font_scale = 0.62
        stroke_w = 0

    glyph = _render_centered_text_layer(
        W,
        "中",
        FONT_ZH_BOLD,
        int(round(W * font_scale)),
        fill=(255, 255, 255, 255),
        cy_shift=cy_shift,
        y_optical_frac=-0.005,
        stroke_width=stroke_w,
    )
    base = _composite_with_shadow(base, glyph, size, shadow_opacity=0.26)
    return _downsample(base, size)


# ---------------------------------------------------------------------------
# Icon 3: en.ico (Taskbar English mode — Frosted pearl squircle + cobalt 'EN')
# ---------------------------------------------------------------------------

def render_en_icon(size: int) -> Image.Image:
    """Taskbar English mode: Frosted pearl-white squircle, cobalt border, bold deep-cobalt 'EN'."""
    base = render_frosted_pearl_squircle(size)
    W = size * SUPERSAMPLE
    cy_shift = (-size * 0.022 * 0.45 * SUPERSAMPLE) if size >= 48 else 0.0

    # Deep rich cobalt for maximum contrast on frosted pearl
    text_col = (14, 65, 168, 255)  # #0E41A8

    if size <= 16:
        # Pixel-grid-snapped crisp geometric EN at 16px (clear open white gaps inside E & N)
        glyph = _render_geometric_en(
            W, size, text_col, cy_shift, w_frac=0.625, h_frac=0.45, st_px=1.18, gap_px=1.25
        )
    elif size <= 20:
        glyph = _render_geometric_en(
            W, size, text_col, cy_shift, w_frac=0.61, h_frac=0.45, st_px=1.42, gap_px=1.55
        )
    elif size <= 24:
        glyph = _render_geometric_en(
            W, size, text_col, cy_shift, w_frac=0.60, h_frac=0.44, st_px=1.72, gap_px=1.80
        )
    else:
        # Crisp Segoe UI Bold uppercase EN at >= 32px
        font_scale = 0.46 if size <= 32 else 0.455
        spacing = -W * 0.010
        glyph = _render_centered_text_layer(
            W,
            "EN",
            FONT_EN_BOLD,
            int(round(W * font_scale)),
            fill=text_col,
            cy_shift=cy_shift,
            y_optical_frac=0.0,
            stroke_width=0,
            letter_spacing_px=spacing,
        )

    base.alpha_composite(glyph)
    return _downsample(base, size)


def _render_geometric_en(
    W: int,
    size: int,
    color: Tuple[int, int, int, int],
    cy_shift: float,
    w_frac: float,
    h_frac: float,
    st_px: float,
    gap_px: float,
) -> Image.Image:
    """Crisp pixel-snapped geometric vector 'EN' tuned for tiny 16/20/24px taskbar icons."""
    layer = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)

    st = st_px * SUPERSAMPLE
    gap = gap_px * SUPERSAMPLE
    total_w = round(size * w_frac) * SUPERSAMPLE
    total_h = round(size * h_frac) * SUPERSAMPLE
    # Snap height to odd/even parity that centers cleanly on target pixel grid
    if (size - int(round(total_h / SUPERSAMPLE))) % 2 != 0:
        total_h += SUPERSAMPLE
    if (size - int(round(total_w / SUPERSAMPLE))) % 2 != 0:
        total_w += SUPERSAMPLE

    rad = st * 0.14
    e_w = (total_w - gap) * 0.44
    n_w = (total_w - gap) * 0.56

    x0 = (W - total_w) * 0.5
    y0 = (W - total_h) * 0.5 + cy_shift
    y1 = y0 + total_h

    # --- E ---
    d.rounded_rectangle([x0, y0, x0 + st, y1], radius=rad, fill=color)
    d.rounded_rectangle([x0, y0, x0 + e_w, y0 + st], radius=rad, fill=color)
    d.rounded_rectangle([x0, y1 - st, x0 + e_w, y1], radius=rad, fill=color)
    mid_y0 = (y0 + y1 - st) * 0.5
    d.rounded_rectangle([x0, mid_y0, x0 + e_w * 0.86, mid_y0 + st], radius=rad, fill=color)

    # --- N ---
    nx0 = x0 + e_w + gap
    nx1 = nx0 + n_w
    d.rounded_rectangle([nx0, y0, nx0 + st, y1], radius=rad, fill=color)
    d.rounded_rectangle([nx1 - st, y0, nx1, y1], radius=rad, fill=color)
    # Crisp diagonal stroke of N with generous interior triangles
    diag_poly = [
        (nx0 + st * 0.12, y0),
        (nx0 + st * 0.98, y0),
        (nx1 - st * 0.12, y1),
        (nx1 - st * 0.98, y1),
    ]
    d.polygon(diag_poly, fill=color)

    return layer


# ---------------------------------------------------------------------------
# Icon 4: reload.ico (Maintenance / Deploying — Teal-cyan sync arrows)
# ---------------------------------------------------------------------------

def _draw_thick_arc_arrow(
    draw: ImageDraw.ImageDraw,
    cx: float,
    cy: float,
    radius: float,
    thickness: float,
    start_deg: float,
    end_deg: float,
    head_len: float,
    head_half_w: float,
    color: Tuple[int, int, int, int],
) -> None:
    """Draw a smooth anti-aliased circular arc with rounded start cap & crisp arrowhead at end_deg."""
    steps = max(48, int(abs(end_deg - start_deg) * 1.2))
    r_in = radius - thickness * 0.5
    r_out = radius + thickness * 0.5

    outer_pts = []
    inner_pts = []
    for i in range(steps + 1):
        ang = math.radians(start_deg + (end_deg - start_deg) * (i / steps))
        ca, sa = math.cos(ang), math.sin(ang)
        outer_pts.append((cx + r_out * ca, cy + r_out * sa))
        inner_pts.append((cx + r_in * ca, cy + r_in * sa))
    poly = outer_pts + list(reversed(inner_pts))
    draw.polygon(poly, fill=color)

    # Rounded start cap
    a0 = math.radians(start_deg)
    sx, sy = cx + radius * math.cos(a0), cy + radius * math.sin(a0)
    cr = thickness * 0.5
    draw.ellipse([sx - cr, sy - cr, sx + cr, sy + cr], fill=color)

    # Crisp triangular arrowhead pointing along tangent at end_deg (clockwise: +deg in screen Y-down)
    a1 = math.radians(end_deg)
    ca1, sa1 = math.cos(a1), math.sin(a1)
    # Radial outward vector: (ca1, sa1); clockwise tangent in screen coords: (-sa1, ca1)
    tx, ty = -sa1, ca1
    rx, ry = ca1, sa1

    tip_x = cx + radius * ca1 + tx * head_len * 0.62
    tip_y = cy + radius * sa1 + ty * head_len * 0.62
    base_x = cx + radius * ca1 - tx * head_len * 0.42
    base_y = cy + radius * sa1 - ty * head_len * 0.42

    left_x = base_x + rx * head_half_w
    left_y = base_y + ry * head_half_w
    right_x = base_x - rx * head_half_w
    right_y = base_y - ry * head_half_w
    draw.polygon([(tip_x, tip_y), (left_x, left_y), (right_x, right_y)], fill=color)


def render_reload_icon(size: int) -> Image.Image:
    """Maintenance/Deploying: Teal-cyan squircle with crisp white circular dual sync arrows."""
    base = render_cyber_squircle(
        size,
        c_tl=(20, 200, 198),   # vibrant luminous aqua-teal
        c_mid=(6, 168, 188),   # crisp cyan-teal
        c_br=(13, 120, 168),   # deep oceanic teal-cobalt
        glow_rgb=(153, 246, 228),
    )
    W = size * SUPERSAMPLE
    cy_shift = (-size * 0.022 * 0.45 * SUPERSAMPLE) if size >= 48 else 0.0

    glyph = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    d = ImageDraw.Draw(glyph)

    cx = W * 0.5
    cy = W * 0.5 + cy_shift

    if size <= 16:
        rad = W * 0.275
        thick = W * 0.088
        head_l = W * 0.180
        head_hw = W * 0.145
        arc_span = 110.0
    elif size <= 20:
        rad = W * 0.272
        thick = W * 0.088
        head_l = W * 0.175
        head_hw = W * 0.140
        arc_span = 114.0
    elif size <= 24:
        rad = W * 0.270
        thick = W * 0.088
        head_l = W * 0.172
        head_hw = W * 0.135
        arc_span = 118.0
    else:
        rad = W * 0.265
        thick = W * 0.090
        head_l = W * 0.170
        head_hw = W * 0.122
        arc_span = 126.0

    white = (255, 255, 255, 255)
    # Upper-right arc (starts around 215 deg -> ends at 215 + span)
    _draw_thick_arc_arrow(d, cx, cy, rad, thick, 212.0, 212.0 + arc_span, head_l, head_hw, white)
    # Lower-left arc (symmetric +180 deg)
    _draw_thick_arc_arrow(d, cx, cy, rad, thick, 32.0, 32.0 + arc_span, head_l, head_hw, white)

    base = _composite_with_shadow(base, glyph, size, shadow_color=(6, 56, 72), shadow_opacity=0.25)
    return _downsample(base, size)


# ---------------------------------------------------------------------------
# Icon 5: full.ico (Full-width mode — Crisp white luminous full circle)
# ---------------------------------------------------------------------------

def render_full_icon(size: int) -> Image.Image:
    """Full-width mode: Matching cyber-blue squircle with crisp solid white full circle."""
    base = render_cyber_squircle(
        size,
        c_tl=(6, 182, 212),
        c_mid=(2, 132, 199),
        c_br=(37, 99, 235),
    )
    W = size * SUPERSAMPLE
    cy_shift = (-size * 0.022 * 0.45 * SUPERSAMPLE) if size >= 48 else 0.0

    coords = np.arange(W, dtype=np.float32) + 0.5
    xx, yy = np.meshgrid(coords - W * 0.5, coords - (W * 0.5 + cy_shift))

    r_frac = 0.262 if size <= 24 else 0.265
    r = W * r_frac
    dist = np.sqrt(xx * xx + yy * yy) - r
    aa = max(1.0, SUPERSAMPLE * 0.45)
    alpha = 1.0 - _smoothstep(-aa, aa, dist)

    # Subtle porcelain pearl gradient inside circle on >= 32px for refined depth
    ny = np.clip((yy + r) / max(1.0, 2.0 * r), 0.0, 1.0)
    top_c = np.array((255.0, 255.0, 255.0), dtype=np.float32)
    bot_c = np.array((232.0, 246.0, 255.0), dtype=np.float32) if size >= 32 else top_c
    rgb = top_c * (1.0 - ny[..., None] * 0.65) + bot_c * (ny[..., None] * 0.65)

    arr = np.zeros((W, W, 4), dtype=np.float32)
    arr[..., :3] = rgb
    arr[..., 3] = alpha * 255.0
    glyph = Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGBA")

    base = _composite_with_shadow(base, glyph, size, shadow_opacity=0.26)
    return _downsample(base, size)


# ---------------------------------------------------------------------------
# Icon 6: half.ico (Half-width mode — Crisp white geometric crescent moon)
# ---------------------------------------------------------------------------

def render_half_icon(size: int) -> Image.Image:
    """Half-width mode: Matching cyber-blue squircle with crisp white crescent half-moon."""
    base = render_cyber_squircle(
        size,
        c_tl=(6, 182, 212),
        c_mid=(2, 132, 199),
        c_br=(37, 99, 235),
    )
    W = size * SUPERSAMPLE
    cy_shift = (-size * 0.022 * 0.45 * SUPERSAMPLE) if size >= 48 else 0.0

    coords = np.arange(W, dtype=np.float32) + 0.5
    # Slight optical shift right so crescent center of mass feels balanced
    xx, yy = np.meshgrid(coords - (W * 0.5 + W * 0.025), coords - (W * 0.5 + cy_shift))

    r_outer = W * (0.275 if size <= 24 else 0.278)
    # Carve out upper-right offset circle to form a bold, balanced crescent
    if size <= 20:
        cut_dx = r_outer * 0.48
        cut_dy = -r_outer * 0.22
        r_cut = r_outer * 0.76
    else:
        cut_dx = r_outer * 0.52
        cut_dy = -r_outer * 0.26
        r_cut = r_outer * 0.83

    d_outer = np.sqrt(xx * xx + yy * yy) - r_outer
    d_cut = np.sqrt((xx - cut_dx) ** 2 + (yy - cut_dy) ** 2) - r_cut
    # Boolean subtraction: max(d_outer, -d_cut)
    sdf = np.maximum(d_outer, -d_cut)

    aa = max(1.0, SUPERSAMPLE * 0.45)
    alpha = 1.0 - _smoothstep(-aa, aa, sdf)

    ny = np.clip((yy + r_outer) / max(1.0, 2.0 * r_outer), 0.0, 1.0)
    top_c = np.array((255.0, 255.0, 255.0), dtype=np.float32)
    bot_c = np.array((232.0, 246.0, 255.0), dtype=np.float32) if size >= 32 else top_c
    rgb = top_c * (1.0 - ny[..., None] * 0.65) + bot_c * (ny[..., None] * 0.65)

    arr = np.zeros((W, W, 4), dtype=np.float32)
    arr[..., :3] = rgb
    arr[..., 3] = alpha * 255.0
    glyph = Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGBA")

    base = _composite_with_shadow(base, glyph, size, shadow_opacity=0.26)
    return _downsample(base, size)


# ---------------------------------------------------------------------------
# Standard Windows hybrid ICO writer (DIB <= 64px, PNG for 256px)
# ---------------------------------------------------------------------------

def _encode_dib_entry(im: Image.Image) -> bytes:
    """Encode an RGBA Pillow image as 32-bit BGRA bottom-up DIB + 1bpp AND mask."""
    im = im.convert("RGBA")
    w, h = im.size
    arr = np.asarray(im, dtype=np.uint8)

    # Bottom-up BGRA
    flipped = arr[::-1, :, :]
    bgra = flipped[:, :, [2, 1, 0, 3]]
    xor_bytes = bgra.tobytes()

    # 1-bit AND mask (bottom-up, MSB first, 1 = transparent where alpha == 0)
    and_stride = ((w + 31) // 32) * 4
    and_rows = bytearray(and_stride * h)
    alpha_flipped = flipped[:, :, 3]
    for y in range(h):
        row_off = y * and_stride
        row_a = alpha_flipped[y]
        for x in range(w):
            if row_a[x] == 0:
                and_rows[row_off + (x >> 3)] |= 0x80 >> (x & 7)

    header = struct.pack(
        "<IIIHHIIIIII",
        40,                       # biSize
        w,                        # biWidth
        h * 2,                    # biHeight (XOR + AND)
        1,                        # biPlanes
        32,                       # biBitCount
        0,                        # biCompression (BI_RGB)
        len(xor_bytes) + len(and_rows),  # biSizeImage
        0,                        # biXPelsPerMeter
        0,                        # biYPelsPerMeter
        0,                        # biClrUsed
        0,                        # biClrImportant
    )
    return header + xor_bytes + bytes(and_rows)


def _encode_png_entry(im: Image.Image) -> bytes:
    buf = io.BytesIO()
    im.convert("RGBA").save(buf, format="PNG", optimize=True)
    return buf.getvalue()


def save_hybrid_ico(path: pathlib.Path, images_by_size: Dict[int, Image.Image], sizes: Iterable[int] = ICO_SIZES) -> None:
    """Write a Windows Vista+ standard multi-resolution .ico file."""
    ordered = [(s, images_by_size[s]) for s in sizes]
    payloads: List[Tuple[int, bytes]] = []
    for s, im in ordered:
        if s >= 256:
            payloads.append((s, _encode_png_entry(im)))
        else:
            payloads.append((s, _encode_dib_entry(im)))

    count = len(payloads)
    header = struct.pack("<HHH", 0, 1, count)
    offset = 6 + count * 16
    dir_entries = bytearray()
    for s, data in payloads:
        bw = 0 if s >= 256 else s
        bh = 0 if s >= 256 else s
        dir_entries.extend(struct.pack("<BBBBHHII", bw, bh, 0, 0, 1, 32, len(data), offset))
        offset += len(data)

    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as f:
        f.write(header)
        f.write(dir_entries)
        for _, data in payloads:
            f.write(data)


# ---------------------------------------------------------------------------
# Composite visual inspection sheet (dark & light Windows 11 taskbars)
# ---------------------------------------------------------------------------

def render_preview_sheet(
    rendered_icons: Dict[str, Dict[int, Image.Image]],
    out_path: pathlib.Path,
) -> None:
    """Generate a high-clarity verification sheet on BOTH dark & light taskbars."""
    names = ["weasel", "zh", "en", "reload", "full", "half"]
    labels = {
        "weasel": "weasel / Setup",
        "zh": "zh (CN)",
        "en": "en (EN)",
        "reload": "reload",
        "full": "full (Full-W)",
        "half": "half (Half-W)",
    }
    # Prepare 128px previews by downscaling 256px cleanly
    icons_with_128: Dict[str, Dict[int, Image.Image]] = {}
    for k in names:
        d = dict(rendered_icons[k])
        d[128] = d[256].resize((128, 128), Image.Resampling.LANCZOS)
        icons_with_128[k] = d

    W = 1180
    H = 1280
    sheet = Image.new("RGBA", (W, H), (240, 245, 252, 255))
    draw = ImageDraw.Draw(sheet)

    f_title = load_font(FONT_EN_BOLD, 22)
    f_sub = load_font(FONT_UI_REG, 13)
    f_sec = load_font(FONT_UI_SEMI, 14)
    f_lbl = load_font(FONT_UI_SEMI, 12)
    f_tiny = load_font(FONT_UI_REG, 11)

    draw.text((28, 16), "Like_En Light Futuristic Icon Set — Multi-Resolution Visual Verification", font=f_title, fill=(15, 23, 42, 255))
    draw.text(
        (28, 46),
        "Every .ico contains [16, 20, 24, 32, 48, 64, 256] RGBA | Verified at 16, 24, 32, 64, 128px on Dark & Light Windows 11 Taskbars",
        font=f_sub,
        fill=(71, 85, 105, 255),
    )

    def draw_full_panel(
        y_top: int,
        title: str,
        bg_col: Tuple[int, int, int, int],
        strip_col: Tuple[int, int, int, int],
        text_col: Tuple[int, int, int, int],
        muted_col: Tuple[int, int, int, int],
        border_col: Tuple[int, int, int, int],
    ) -> int:
        panel_h = 468
        draw.rounded_rectangle([24, y_top, W - 24, y_top + panel_h], radius=14, fill=bg_col, outline=border_col, width=1)
        draw.text((42, y_top + 14), title, font=f_sec, fill=text_col)

        col_x_start = 155
        col_step = 165

        for idx, k in enumerate(names):
            cx = col_x_start + idx * col_step + 55
            lbl = labels[k]
            tw = draw.textlength(lbl, font=f_lbl)
            draw.text((cx - tw * 0.5, y_top + 40), lbl, font=f_lbl, fill=text_col)

        # Simulated Windows 11 taskbar strip background for small sizes (16, 24, 32)
        draw.rounded_rectangle([38, y_top + 64, W - 38, y_top + 206], radius=10, fill=strip_col)

        rows = [
            (16, y_top + 82, "16 px (100% tray)"),
            (24, y_top + 122, "24 px (150% tray)"),
            (32, y_top + 174, "32 px (200% bar)"),
            (64, y_top + 252, "64 px (Explorer)"),
            (128, y_top + 378, "128 px (HiDPI)"),
        ]
        for sz, cy, rlbl in rows:
            draw.text((48, cy - 7), rlbl, font=f_tiny, fill=muted_col)
            for idx, k in enumerate(names):
                cx = col_x_start + idx * col_step + 55
                im = icons_with_128[k][sz]
                sheet.alpha_composite(im, (int(cx - sz // 2), int(cy - sz // 2)))
        return y_top + panel_h

    y_next = draw_full_panel(
        76,
        "DARK WINDOWS 11 TASKBAR (#1E1B2E Panel / #18181B Tray Strip)",
        bg_col=(30, 27, 46, 255),
        strip_col=(24, 24, 27, 255),
        text_col=(241, 245, 249, 255),
        muted_col=(161, 161, 170, 255),
        border_col=(56, 52, 78, 255),
    )
    y_next = draw_full_panel(
        y_next + 18,
        "LIGHT WINDOWS 11 TASKBAR (#F3F6FA Panel / #E9EEF5 Tray Strip)",
        bg_col=(243, 246, 250, 255),
        strip_col=(233, 238, 245, 255),
        text_col=(15, 23, 42, 255),
        muted_col=(100, 116, 139, 255),
        border_col=(203, 213, 225, 255),
    )

    # Bottom pixel-level zoom inspection strip: 16px & 20px magnified 4x (NEAREST)
    zy = y_next + 18
    zh = H - zy - 20
    draw.rounded_rectangle([24, zy, W - 24, zy + zh], radius=14, fill=(255, 255, 255, 255), outline=(203, 213, 225, 255), width=1)
    draw.text((42, zy + 12), "4x PIXEL-GRID ZOOM CHECK — 16px (Left) & 20px (Right) on Dark / Light Chips", font=f_sec, fill=(15, 23, 42, 255))

    col_x_start = 60
    col_step = 182
    for idx, k in enumerate(names):
        bx = col_x_start + idx * col_step
        draw.text((bx, zy + 38), labels[k], font=f_lbl, fill=(51, 65, 85, 255))
        # Dark chip + Light chip for 16px @ 4x (64x64)
        im16_z = rendered_icons[k][16].resize((64, 64), Image.Resampling.NEAREST)
        im20_z = rendered_icons[k][20].resize((80, 80), Image.Resampling.NEAREST)
        draw.rounded_rectangle([bx, zy + 58, bx + 76, zy + 148], radius=8, fill=(24, 24, 27, 255))
        sheet.alpha_composite(im16_z, (bx + 6, zy + 70))
        draw.rounded_rectangle([bx + 82, zy + 58, bx + 172, zy + 148], radius=8, fill=(243, 246, 250, 255), outline=(203, 213, 225, 255))
        sheet.alpha_composite(im20_z, (bx + 87, zy + 63))
        draw.text((bx + 18, zy + 152), "16px x4", font=f_tiny, fill=(100, 116, 139, 255))
        draw.text((bx + 104, zy + 152), "20px x4", font=f_tiny, fill=(100, 116, 139, 255))

    out_path.parent.mkdir(parents=True, exist_ok=True)
    sheet.convert("RGB").save(out_path, format="PNG", optimize=True)


def generate_all(preview_path: pathlib.Path | None = None) -> None:
    generators = {
        "weasel": render_weasel_icon,
        "zh": render_zh_icon,
        "en": render_en_icon,
        "reload": render_reload_icon,
        "full": render_full_icon,
        "half": render_half_icon,
    }

    rendered: Dict[str, Dict[int, Image.Image]] = {}
    for name, fn in generators.items():
        rendered[name] = {sz: fn(sz) for sz in ICO_SIZES}

    targets = [
        (WEASEL_RES_DIR / "weasel.ico", rendered["weasel"]),
        (WEASEL_RES_DIR / "zh.ico", rendered["zh"]),
        (WEASEL_RES_DIR / "en.ico", rendered["en"]),
        (WEASEL_RES_DIR / "reload.ico", rendered["reload"]),
        (WEASEL_RES_DIR / "full.ico", rendered["full"]),
        (WEASEL_RES_DIR / "half.ico", rendered["half"]),
        (WEASEL_SETUP_ICO, rendered["weasel"]),
    ]

    for path, imgs in targets:
        save_hybrid_ico(path, imgs, ICO_SIZES)
        print(f"Wrote {path} ({path.stat().st_size:,} bytes, layers={list(ICO_SIZES)})")

    if preview_path is not None:
        render_preview_sheet(rendered, preview_path)
        print(f"Wrote preview {preview_path} ({preview_path.stat().st_size:,} bytes)")


def main() -> None:
    parser = argparse.ArgumentParser(description="Generate Like_En Light Futuristic icons.")
    parser.add_argument("--preview", type=pathlib.Path, default=None, help="Optional output PNG for visual inspection.")
    args = parser.parse_args()
    generate_all(args.preview)


if __name__ == "__main__":
    main()
