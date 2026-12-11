"""
Generates Dark-Theme Vibrant Apple Liquid Glass icons (.ico) and startup logo artwork
for LHDC Streamer.

Outputs (in source/assets/):
  - lhdc_app.ico        : Multi-size app / exe / Windows Startup Apps / Volume Mixer icon
  - tray_idle.ico       : System tray icon (disconnected - dark glass + bright ice-violet)
  - tray_connected.ico  : System tray icon (connected - dark glass + vibrant neon amber)
  - tray_streaming.ico  : System tray icon (streaming - dark glass + electric cyan-emerald)
  - splash_card.bin     : Premultiplied BGRA bitmap for the translucent startup logo overlay
  - preview_all.png     : Visual verification sheet on dark & light backgrounds
"""

import os
import struct
import numpy as np
from PIL import Image, ImageDraw, ImageFont

OUT_DIR = os.path.dirname(os.path.abspath(__file__))


def smoothstep(edge0, edge1, x):
    t = np.clip((x - edge0) / (edge1 - edge0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def squircle_sdf(x, y, rx, ry, n=4.6):
    ax = np.abs(x) / rx
    ay = np.abs(y) / ry
    val = (ax ** n + ay ** n) ** (1.0 / n)
    return (val - 1.0) * min(rx, ry)


def sd_arc(px, py, cx, cy, r, angle_half, center_angle=-np.pi / 2.0):
    dx = px - cx
    dy = py - cy
    ang = np.arctan2(dy, dx)
    diff = (ang - center_angle + np.pi) % (2.0 * np.pi) - np.pi
    clamped = np.clip(diff, -angle_half, angle_half)
    tx = cx + r * np.cos(center_angle + clamped)
    ty = cy + r * np.sin(center_angle + clamped)
    return np.sqrt((px - tx) ** 2 + (py - ty) ** 2)


def sd_rounded_box(px, py, cx, cy, bx, by, r):
    qx = np.abs(px - cx) - (bx - r)
    qy = np.abs(py - cy) - (by - r)
    outside = np.sqrt(np.maximum(qx, 0.0) ** 2 + np.maximum(qy, 0.0) ** 2)
    inside = np.minimum(np.maximum(qx, qy), 0.0)
    return outside + inside - r


def composite_over(dst, src):
    sa = src[..., 3:4]
    da = dst[..., 3:4]
    out_a = sa + da * (1.0 - sa)
    out_rgb = np.where(
        out_a > 1e-6,
        (src[..., :3] * sa + dst[..., :3] * da * (1.0 - sa)) / np.maximum(out_a, 1e-6),
        0.0,
    )
    return np.concatenate([out_rgb, out_a], axis=-1)


def render_glass_icon(size=512, theme="app", for_small_tray=False):
    """
    Renders a Dark-Theme Apple Liquid Glass squircle icon with vibrant neon/prismatic
    refraction, glowing specular rim, and luminous sculpted audio emblem.
    """
    coords = (np.arange(size, dtype=np.float32) + 0.5) / size * 2.0 - 1.0
    x, y = np.meshgrid(coords, coords)
    px_size = 2.0 / size

    # Rich dark jewel-tone glass base + vivid neon accents per theme
    # (bg_tl, bg_br, rim_a, rim_b, glyph_a, glyph_b, wave_a, wave_b, show_waves)
    themes = {
        "app": (
            np.array([0.00, 0.56, 0.78], dtype=np.float32),   # vivid deep electric cyan top-left
            np.array([0.62, 0.06, 0.44], dtype=np.float32),   # vivid deep neon magenta bottom-right
            np.array([0.10, 0.98, 1.00], dtype=np.float32),   # electric cyan rim
            np.array([1.00, 0.25, 0.85], dtype=np.float32),   # hot magenta rim
            np.array([1.00, 1.00, 1.00], dtype=np.float32),   # pure crisp white headphones
            np.array([0.82, 0.95, 1.00], dtype=np.float32),
            np.array([0.00, 1.00, 0.92], dtype=np.float32),   # bright neon aqua bars
            np.array([1.00, 0.30, 0.80], dtype=np.float32),   # bright neon pink bars
            True,
        ),
        "idle": (
            np.array([0.18, 0.28, 0.68], dtype=np.float32),   # rich electric sapphire-indigo
            np.array([0.40, 0.12, 0.62], dtype=np.float32),   # rich royal violet
            np.array([0.55, 0.78, 1.00], dtype=np.float32),
            np.array([0.82, 0.48, 1.00], dtype=np.float32),
            np.array([1.00, 1.00, 1.00], dtype=np.float32),
            np.array([0.88, 0.93, 1.00], dtype=np.float32),
            np.array([0.65, 0.82, 1.00], dtype=np.float32),
            np.array([0.75, 0.60, 1.00], dtype=np.float32),
            False,
        ),
        "connected": (
            np.array([0.76, 0.44, 0.02], dtype=np.float32),   # rich vivid amber-gold
            np.array([0.62, 0.16, 0.02], dtype=np.float32),   # deep fiery tangerine
            np.array([1.00, 0.90, 0.28], dtype=np.float32),
            np.array([1.00, 0.48, 0.12], dtype=np.float32),
            np.array([1.00, 1.00, 1.00], dtype=np.float32),
            np.array([1.00, 0.92, 0.72], dtype=np.float32),
            np.array([1.00, 0.86, 0.20], dtype=np.float32),
            np.array([1.00, 0.48, 0.10], dtype=np.float32),
            False,
        ),
        "streaming": (
            np.array([0.00, 0.62, 0.42], dtype=np.float32),   # vivid deep neon emerald
            np.array([0.00, 0.42, 0.66], dtype=np.float32),   # vivid deep electric cyan
            np.array([0.18, 1.00, 0.72], dtype=np.float32),
            np.array([0.08, 0.92, 1.00], dtype=np.float32),
            np.array([1.00, 1.00, 1.00], dtype=np.float32),
            np.array([0.82, 1.00, 0.94], dtype=np.float32),
            np.array([0.20, 1.00, 0.72], dtype=np.float32),
            np.array([0.10, 0.94, 1.00], dtype=np.float32),
            True,
        ),
    }
    bg_tl, bg_br, rim_a, rim_b, glyph_a, glyph_b, wave_a, wave_b, show_waves = themes[theme]

    r_sq = 0.88 if for_small_tray else 0.84
    d_sq = squircle_sdf(x, y, r_sq, r_sq, n=4.6)

    canvas = np.zeros((size, size, 4), dtype=np.float32)

    # 1. Soft dark ambient drop shadow
    if not for_small_tray:
        d_sh = squircle_sdf(x, y - 0.045, r_sq * 0.98, r_sq * 0.98, n=4.6)
        sh_a = (1.0 - smoothstep(-0.02, 0.14, d_sh)) * 0.44
        shadow = np.zeros((size, size, 4), dtype=np.float32)
        shadow[..., 3] = sh_a
        canvas = composite_over(canvas, shadow)

    # 2. Rich Dark-Jewel Translucent Liquid Glass Body (vivid color + deep center contrast, zero white glare)
    body_mask = 1.0 - smoothstep(-px_size * 0.9, px_size * 0.9, d_sq)

    # Smooth rich diagonal color sweep across the dark glass
    diag = np.clip((x * 0.65 + y * 0.75 + 1.15) / 2.30, 0.0, 1.0)[..., None]
    body_rgb = bg_tl * (1.0 - diag) + bg_br * diag

    # Deepen the very center slightly (vignette) so the white headphones pop with rich contrast
    center_r = np.sqrt((x * 0.85) ** 2 + ((y - 0.04) * 0.85) ** 2)
    vignette = 0.48 + 0.52 * smoothstep(0.10, 0.88, center_r)
    body_rgb = body_rgb * vignette[..., None]

    # Add saturated inner glass refraction glow near corners (pure color, never white!)
    d_tl = np.sqrt(((x + 0.55) * 0.85) ** 2 + ((y + 0.55) * 0.85) ** 2)
    d_br = np.sqrt(((x - 0.55) * 0.85) ** 2 + ((y - 0.55) * 0.85) ** 2)
    body_rgb = np.clip(
        body_rgb
        + rim_a * (np.exp(-(d_tl ** 2) / 0.34) * 0.30)[..., None]
        + rim_b * (np.exp(-(d_br ** 2) / 0.36) * 0.32)[..., None],
        0.0, 1.0
    )

    # Subtle, crisp top-rim glass gloss (very light so it never washes out the headphones)
    sheen_band = (1.0 - smoothstep(-0.84, -0.54, y)) * (1.0 - np.abs(x) * 0.45) * 0.09
    body_rgb = np.clip(body_rgb + sheen_band[..., None], 0.0, 1.0)

    # Translucent dark crystal (semi-transparent ~84% in center, ~96% at refracting edge)
    edge_band = smoothstep(-0.18, -0.01, d_sq) * body_mask
    glass_alpha = (0.84 + edge_band * 0.12) * body_mask
    canvas = composite_over(canvas, np.concatenate([body_rgb, np.clip(glass_alpha, 0.0, 1.0)[..., None]], axis=-1))

    # 3. Crisp Vivid Prismatic Liquid Glass Rim
    rim_w = 0.060 if for_small_tray else 0.042
    rim_mask = (1.0 - smoothstep(0.0, rim_w, np.abs(d_sq + rim_w * 0.45))) * body_mask
    ang = np.arctan2(y, x)
    sweep = np.clip((x + y + 1.6) / 3.2, 0.0, 1.0)[..., None]
    rim_col = rim_a * (1.0 - sweep) + rim_b * sweep
    light_tl = np.maximum(0.0, np.cos(ang + 2.356)) ** 1.6
    light_br = np.maximum(0.0, np.cos(ang - 0.785)) ** 1.8
    rim_bright = 0.65 + 0.35 * light_tl + 0.28 * light_br
    spec_white = (np.maximum(0.0, np.cos(ang + 2.356)) ** 6.0)[..., None] * 0.28
    rim_rgb = np.clip(rim_col * rim_bright[..., None] + spec_white, 0.0, 1.0)
    canvas = composite_over(canvas, np.concatenate([rim_rgb, np.clip(rim_mask * 0.96, 0.0, 1.0)[..., None]], axis=-1))

    # 4. Sculpted Crisp Headphones + Vivid Equalizer Waveform
    scale = 1.08 if for_small_tray else 0.98
    gx = x / scale
    gy = (y - 0.02) / scale

    d_band = sd_arc(gx, gy, 0.0, 0.04, 0.43, np.pi * 0.47, -np.pi / 2.0) - (0.076 if for_small_tray else 0.064)
    cup_w = 0.130 if for_small_tray else 0.118
    cup_h = 0.220 if for_small_tray else 0.208
    cup_r = 0.095 if for_small_tray else 0.088
    d_left = sd_rounded_box(gx, gy, -0.40, 0.20, cup_w, cup_h, cup_r)
    d_right = sd_rounded_box(gx, gy, 0.40, 0.20, cup_w, cup_h, cup_r)
    d_hp = np.minimum(d_band, np.minimum(d_left, d_right))

    # Tight dark contrast shadow behind the headphones so they pop cleanly off the vivid colors
    hp_sh_a = (1.0 - smoothstep(0.0, 0.13, d_hp)) * 0.68 * body_mask
    hp_sh = np.zeros((size, size, 4), dtype=np.float32)
    hp_sh[..., 3] = hp_sh_a
    canvas = composite_over(canvas, hp_sh)

    # Crisp pure-white-to-tinted headphones body
    hp_mask = 1.0 - smoothstep(-px_size * 0.9, px_size * 0.9, d_hp)
    gt_hp = np.clip((gy + 0.42) / 0.95, 0.0, 1.0)[..., None]
    hp_rgb = glyph_a * (1.0 - gt_hp) + glyph_b * gt_hp
    canvas = composite_over(canvas, np.concatenate([hp_rgb, (hp_mask * 0.99)[..., None]], axis=-1))

    # Vivid neon acoustic waveform bars in the center (5 bars for app, 3 for small tray)
    if show_waves:
        if for_small_tray:
            bw = 0.044
            d_w0 = sd_rounded_box(gx, gy, 0.0, 0.19, bw, 0.155, bw)
            d_w1 = sd_rounded_box(gx, gy, -0.12, 0.19, bw, 0.092, bw)
            d_w2 = sd_rounded_box(gx, gy, 0.12, 0.19, bw, 0.092, bw)
            d_waves = np.minimum(d_w0, np.minimum(d_w1, d_w2))
        else:
            bw = 0.028
            bars = [
                (-0.18, 0.075),
                (-0.09, 0.135),
                ( 0.00, 0.185),
                ( 0.09, 0.135),
                ( 0.18, 0.075),
            ]
            d_waves = np.full_like(gx, 10.0)
            for bx_pos, bh in bars:
                d_waves = np.minimum(d_waves, sd_rounded_box(gx, gy, bx_pos, 0.18, bw, bh, bw))

        # Horizontal vibrant neon gradient across the bars (cyan -> violet -> magenta/aqua)
        wx = np.clip((gx + 0.22) / 0.44, 0.0, 1.0)[..., None]
        w_rgb = wave_a * (1.0 - wx) + wave_b * wx

        # Soft neon bloom around the bars
        w_bloom = (1.0 - smoothstep(-0.01, 0.14, d_waves)) * 0.55 * body_mask
        canvas = composite_over(canvas, np.concatenate([w_rgb, w_bloom[..., None]], axis=-1))

        # Crisp glowing bar cores (brightened slightly in center)
        w_mask = 1.0 - smoothstep(-px_size * 0.9, px_size * 0.9, d_waves)
        w_core = np.clip(w_rgb * 0.78 + 0.28, 0.0, 1.0)
        canvas = composite_over(canvas, np.concatenate([w_core, (w_mask * 0.99)[..., None]], axis=-1))

    rgba = np.clip(canvas * 255.0 + 0.5, 0, 255).astype(np.uint8)
    return Image.fromarray(rgba, mode="RGBA")


def save_ico(path, master_img, sizes):
    imgs = [master_img.resize((s, s), Image.Resampling.LANCZOS) for s in sizes]
    imgs[-1].save(path, format="ICO", sizes=[(s, s) for s in sizes], append_images=imgs[:-1])


def render_splash_card(app_icon_img):
    """
    Renders a Dark-Theme Vibrant Apple Liquid Glass startup logo pill/card (380x124)
    at 2x supersampling (760x248).
    """
    W, H = 760, 248
    xs = (np.arange(W, dtype=np.float32) + 0.5) / W * 2.0 - 1.0
    ys = (np.arange(H, dtype=np.float32) + 0.5) / H * 2.0 - 1.0
    aspect = W / H
    x, y = np.meshgrid(xs * aspect, ys)
    px = 2.0 / H

    bx, by, rad = aspect - 0.18, 1.0 - 0.22, 0.44
    d_card = sd_rounded_box(x, y, 0.0, 0.0, bx, by, rad)

    canvas = np.zeros((H, W, 4), dtype=np.float32)

    # 1. Floating dark ambient shadow
    d_sh = sd_rounded_box(x, y - 0.055, 0.0, 0.0, bx * 0.99, by * 0.98, rad)
    sh_a = (1.0 - smoothstep(-0.02, 0.20, d_sh)) * 0.48
    shadow = np.zeros((H, W, 4), dtype=np.float32)
    shadow[..., 3] = sh_a
    canvas = composite_over(canvas, shadow)

    # 2. Deep dark obsidian translucent Liquid Glass body
    mask = 1.0 - smoothstep(-px * 0.9, px * 0.9, d_card)
    gt = np.clip((y + by) / (2.0 * by), 0.0, 1.0)
    c_top = np.array([0.08, 0.09, 0.15], dtype=np.float32)
    c_bot = np.array([0.03, 0.04, 0.07], dtype=np.float32)
    rgb = c_top * (1.0 - gt[..., None]) + c_bot * gt[..., None]

    # Vibrant cyan & magenta-violet internal glass caustics
    g_left = np.exp(-(((x + 1.85) * 0.62) ** 2 + (y * 0.95) ** 2) / 0.85) * 0.36
    g_right = np.exp(-(((x - 1.70) * 0.55) ** 2 + ((y - 0.35) * 0.9) ** 2) / 0.95) * 0.28
    rgb = np.clip(
        rgb
        + np.array([0.00, 0.90, 1.00], dtype=np.float32) * g_left[..., None]
        + np.array([0.92, 0.16, 0.72], dtype=np.float32) * g_right[..., None],
        0.0, 1.0
    )

    # Crisp glass sheen across top
    sheen = (1.0 - smoothstep(-0.78, -0.08, y)) * 0.13 * mask
    rgb = np.clip(rgb + sheen[..., None], 0.0, 1.0)

    alpha = (0.84 + smoothstep(-0.14, 0.0, d_card) * 0.11) * mask
    canvas = composite_over(canvas, np.concatenate([rgb, alpha[..., None]], axis=-1))

    # 3. Prismatic neon cyan -> violet -> magenta Liquid Glass rim
    rim_w = 0.032
    rim_m = (1.0 - smoothstep(0.0, rim_w, np.abs(d_card + rim_w * 0.45))) * mask
    rx_t = np.clip((x + bx) / (2.0 * bx), 0.0, 1.0)[..., None]
    c_cyan = np.array([0.05, 0.96, 1.00], dtype=np.float32)
    c_viol = np.array([0.58, 0.32, 1.00], dtype=np.float32)
    c_pink = np.array([1.00, 0.22, 0.75], dtype=np.float32)
    rim_col = np.where(
        rx_t < 0.5,
        c_cyan * (1.0 - rx_t * 2.0) + c_viol * (rx_t * 2.0),
        c_viol * (1.0 - (rx_t - 0.5) * 2.0) + c_pink * ((rx_t - 0.5) * 2.0),
    )
    top_light = np.clip(0.70 - y * 0.40, 0.45, 1.0)[..., None]
    rim_rgb = np.clip(rim_col * top_light + 0.12 * (1.0 - gt[..., None]), 0.0, 1.0)
    canvas = composite_over(canvas, np.concatenate([rim_rgb, (rim_m * 0.92)[..., None]], axis=-1))

    img = Image.fromarray(np.clip(canvas * 255.0 + 0.5, 0, 255).astype(np.uint8), mode="RGBA")

    # 4. Paste vibrant app icon
    icon_sz = 152
    icon_resized = app_icon_img.resize((icon_sz, icon_sz), Image.Resampling.LANCZOS)
    img.alpha_composite(icon_resized, (60, (H - icon_sz) // 2))

    # 5. High-contrast modern typography
    draw = ImageDraw.Draw(img)
    font_candidates_bold = [
        r"C:\Windows\Fonts\seguisb.ttf",
        r"C:\Windows\Fonts\segoeuib.ttf",
        r"C:\Windows\Fonts\arialbd.ttf",
    ]
    font_candidates_reg = [
        r"C:\Windows\Fonts\segoeui.ttf",
        r"C:\Windows\Fonts\arial.ttf",
    ]
    f_title = next((ImageFont.truetype(p, 52) for p in font_candidates_bold if os.path.exists(p)), ImageFont.load_default())
    f_sub = next((ImageFont.truetype(p, 27) for p in font_candidates_reg if os.path.exists(p)), ImageFont.load_default())

    tx = 234
    draw.text((tx, 72), "LHDC Streamer", font=f_title, fill=(0, 0, 0, 140))
    draw.text((tx, 69), "LHDC Streamer", font=f_title, fill=(255, 255, 255, 252))

    draw.text((tx + 2, 138), "Hi-Res Wireless Audio", font=f_sub, fill=(0, 0, 0, 120))
    draw.text((tx + 2, 136), "Hi-Res Wireless Audio", font=f_sub, fill=(92, 238, 255, 240))

    return img.resize((W // 2, H // 2), Image.Resampling.LANCZOS)


def save_premul_bgra_bin(path, img):
    arr = np.array(img.convert("RGBA"), dtype=np.float32)
    a = arr[..., 3:4] / 255.0
    b = np.clip(arr[..., 2] * a[..., 0] + 0.5, 0, 255).astype(np.uint8)
    g = np.clip(arr[..., 1] * a[..., 0] + 0.5, 0, 255).astype(np.uint8)
    r = np.clip(arr[..., 0] * a[..., 0] + 0.5, 0, 255).astype(np.uint8)
    aa = arr[..., 3].astype(np.uint8)
    bgra = np.stack([b, g, r, aa], axis=-1)
    h, w = bgra.shape[:2]
    with open(path, "wb") as f:
        f.write(struct.pack("<II", w, h))
        f.write(bgra.tobytes())


def main():
    print("Rendering Dark-Theme Vibrant Apple Liquid Glass icons...")
    app_master = render_glass_icon(512, "app", for_small_tray=False)
    idle_master = render_glass_icon(256, "idle", for_small_tray=True)
    conn_master = render_glass_icon(256, "connected", for_small_tray=True)
    stream_master = render_glass_icon(256, "streaming", for_small_tray=True)

    save_ico(os.path.join(OUT_DIR, "lhdc_app.ico"), app_master, [16, 24, 32, 48, 64, 128, 256])
    save_ico(os.path.join(OUT_DIR, "tray_idle.ico"), idle_master, [16, 24, 32, 48, 64])
    save_ico(os.path.join(OUT_DIR, "tray_connected.ico"), conn_master, [16, 24, 32, 48, 64])
    save_ico(os.path.join(OUT_DIR, "tray_streaming.ico"), stream_master, [16, 24, 32, 48, 64])

    app_master.save(os.path.join(OUT_DIR, "lhdc_app_256.png"))

    print("Rendering Dark-Theme Vibrant Apple Liquid Glass startup logo...")
    splash = render_splash_card(app_master)
    splash.save(os.path.join(OUT_DIR, "splash_logo.png"))
    save_premul_bgra_bin(os.path.join(OUT_DIR, "splash_card.bin"), splash)

    # Preview on dark & light wallpapers
    pw, ph = 820, 440
    preview = Image.new("RGBA", (pw, ph), (16, 18, 24, 255))
    draw = ImageDraw.Draw(preview)
    draw.rectangle([0, 0, pw // 2, ph], fill=(14, 16, 22, 255))
    draw.rectangle([pw // 2, 0, pw, ph], fill=(228, 234, 244, 255))

    for col_x in [20, pw // 2 + 20]:
        preview.alpha_composite(app_master.resize((104, 104), Image.Resampling.LANCZOS), (col_x, 20))
        preview.alpha_composite(idle_master.resize((48, 48), Image.Resampling.LANCZOS), (col_x + 126, 48))
        preview.alpha_composite(conn_master.resize((48, 48), Image.Resampling.LANCZOS), (col_x + 190, 48))
        preview.alpha_composite(stream_master.resize((48, 48), Image.Resampling.LANCZOS), (col_x + 254, 48))
        preview.alpha_composite(idle_master.resize((24, 24), Image.Resampling.LANCZOS), (col_x + 126, 114))
        preview.alpha_composite(conn_master.resize((24, 24), Image.Resampling.LANCZOS), (col_x + 164, 114))
        preview.alpha_composite(stream_master.resize((24, 24), Image.Resampling.LANCZOS), (col_x + 202, 114))
        preview.alpha_composite(splash, (col_x - 5, 210))

    preview.save(os.path.join(OUT_DIR, "preview_all.png"))
    print("Done!")


if __name__ == "__main__":
    main()
