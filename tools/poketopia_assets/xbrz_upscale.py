"""Alpha-aware xBRZ 3x pixel-art upscaler for Poketopia 24x24 GBA item icons.

Implements Zenju's xBRZ 3x edge-directed interpolation with perceptual YCbCr
color distance, explicit alpha edge weighting, and premultiplied-alpha color
blending so diagonal outlines curve smoothly into 72x72 HD RGBA sprites without
dark fringes around transparent rims.
"""

from __future__ import annotations

from PIL import Image

try:
    import numpy as np
except ImportError:  # pragma: no cover - fallback for minimal Python envs
    np = None  # type: ignore[assignment]


# Standard Zenju xBRZ thresholds tuned for 16-color GBA pixel art.
_EQUAL_COLOR_TOLERANCE = 30.0
_DOMINANT_DIRECTION_THRESHOLD = 3.6
_STEEP_DIRECTION_THRESHOLD = 2.2


def _rgba_dist(a: "np.ndarray", b: "np.ndarray") -> "np.ndarray":
    """Compute alpha-aware perceptual YCbCr distance between RGBA float32 arrays.

    Args:
        a: Float32 array of shape (..., 4) with channels in [0, 255].
        b: Float32 array of identical shape to `a`.

    Returns:
        Float32 distance array of shape (...). Two fully transparent pixels have
        distance 0.0 regardless of unused RGB payload; opaque vs transparent
        pixels receive a strong alpha penalty so sprite silhouettes stay crisp.
    """
    aa = a[..., 3]
    ba = b[..., 3]
    dr = a[..., 0] - b[..., 0]
    dg = a[..., 1] - b[..., 1]
    db = a[..., 2] - b[..., 2]
    y = 0.2627 * dr + 0.6780 * dg + 0.0593 * db
    cb = 0.5643 * (db - y)
    cr = 0.6781 * (dr - y)
    rgb_d = np.sqrt(y * y + cb * cb + cr * cr)
    min_a = np.minimum(aa, ba) / 255.0
    da = np.abs(aa - ba)
    return np.where((aa == 0.0) & (ba == 0.0), 0.0, rgb_d * min_a + da * 2.0)


def _blend_premul(dst: "np.ndarray", src: "np.ndarray", weight: "np.ndarray") -> "np.ndarray":
    """Blend `src` over `dst` by `weight` in premultiplied RGBA space.

    Args:
        dst: Destination RGBA float32 array of shape (H, W, 4).
        src: Source RGBA float32 array of shape (H, W, 4).
        weight: Per-pixel blend factor in [0, 1] of shape (H, W).

    Returns:
        Blended straight-alpha RGBA float32 array of shape (H, W, 4) with zero
        dark halo leakage when blending opaque outlines against alpha=0 pixels.
    """
    w = np.clip(weight, 0.0, 1.0)[..., None]
    da = dst[..., 3:4]
    sa = src[..., 3:4]
    oa = da * (1.0 - w) + sa * w
    orgb = dst[..., :3] * da * (1.0 - w) + src[..., :3] * sa * w
    safe_a = np.where(oa > 1e-4, oa, 1.0)
    rgb = np.where(oa > 1e-4, orgb / safe_a, 0.0)
    return np.concatenate([rgb, oa], axis=-1)


def _rot_coord(dy: int, dx: int, k: int) -> tuple[int, int]:
    """Rotate integer offset (dy, dx) clockwise by k * 90 degrees."""
    if k == 0:
        return dy, dx
    if k == 1:
        return dx, -dy
    if k == 2:
        return -dy, -dx
    return -dx, dy


def _rot_subpixel(sy: int, sx: int, k: int) -> tuple[int, int]:
    """Rotate subpixel coordinate inside a 3x3 cell [0..2] x [0..2] by k * 90 deg."""
    ry, rx = _rot_coord(sy - 1, sx - 1, k)
    return ry + 1, rx + 1


def upscale_xbrz_3x_rgba(image: Image.Image) -> Image.Image:
    """Upscale a small RGBA pixel-art sprite 3x using alpha-aware xBRZ.

    Args:
        image: Source Pillow image (typically a 24x24 GBA item icon).

    Returns:
        Upscaled RGBA Pillow image of size (width * 3, height * 3).
        Falls back to nearest-neighbor 3x if NumPy is unavailable or dimensions
        are empty.
    """
    rgba = image.convert("RGBA")
    w, h = rgba.size
    if w <= 0 or h <= 0:
        return rgba
    if np is None:
        return rgba.resize((w * 3, h * 3), Image.Resampling.NEAREST)

    arr = np.asarray(rgba, dtype=np.float32)
    # Zero out RGB on fully transparent texels so stale palette bytes never leak.
    arr = np.where(arr[..., 3:4] > 0.0, arr, 0.0)

    # Pad with 2 transparent border pixels so edge silhouettes curve cleanly.
    pad = np.zeros((h + 4, w + 4, 4), dtype=np.float32)
    pad[2 : 2 + h, 2 : 2 + w] = arr

    def P(dy: int, dx: int) -> "np.ndarray":
        return pad[2 + dy : 2 + dy + h, 2 + dx : 2 + dx + w]

    e = P(0, 0)
    out = np.repeat(np.repeat(e, 3, axis=0), 3, axis=1)

    # Pre-pass: evaluate diagonal dominance at every 2x2 junction (h+1 x w+1).
    jh, jw = h + 1, w + 1

    def J(dy: int, dx: int) -> "np.ndarray":
        return pad[1 + dy : 1 + dy + jh, 1 + dx : 1 + dx + jw]

    je, jf, jh_p, ji = J(0, 0), J(0, 1), J(1, 0), J(1, 1)
    jb, jc, jd, jg = J(-1, 0), J(-1, 1), J(0, -1), J(1, -1)
    jf4, ji4, jh5, ji5 = J(0, 2), J(1, 2), J(2, 1), J(2, 2)

    same_ef = _rgba_dist(je, jf) < 1e-3
    same_hi = _rgba_dist(jh_p, ji) < 1e-3
    same_eh = _rgba_dist(je, jh_p) < 1e-3
    same_fi = _rgba_dist(jf, ji) < 1e-3
    skip_j = (same_ef & same_hi) | (same_eh & same_fi)

    # Smaller weight indicates stronger perceptual continuity along that diagonal.
    w_fh = (
        _rgba_dist(je, jc)
        + _rgba_dist(je, jg)
        + _rgba_dist(ji, jh5)
        + _rgba_dist(ji, jf4)
        + 4.0 * _rgba_dist(jh_p, jf)
    )
    w_ei = (
        _rgba_dist(jh_p, jd)
        + _rgba_dist(jh_p, ji5)
        + _rgba_dist(jf, ji4)
        + _rgba_dist(jf, jb)
        + 4.0 * _rgba_dist(je, ji)
    )

    # 0 = none, 1 = normal blend, 2 = dominant blend.
    j_cut_ei = np.where(
        skip_j | (w_fh >= w_ei),
        0,
        np.where(w_ei > _DOMINANT_DIRECTION_THRESHOLD * w_fh, 2, 1),
    )
    j_cut_fh = np.where(
        skip_j | (w_ei >= w_fh),
        0,
        np.where(w_fh > _DOMINANT_DIRECTION_THRESHOLD * w_ei, 2, 1),
    )

    corners_raw = (
        j_cut_ei[1 : 1 + h, 1 : 1 + w],  # rot 0: bottom-right
        j_cut_fh[1 : 1 + h, 0:w],        # rot 1: bottom-left
        j_cut_ei[0:h, 0:w],              # rot 2: top-left
        j_cut_fh[0:h, 1 : 1 + w],        # rot 3: top-right
    )

    # Apply the rotated 3x3 xBRZ blending kernel independently to each corner.
    for k in range(4):
        b_cur = corners_raw[k]
        if not np.any(b_cur > 0):
            continue

        def R(dy: int, dx: int) -> "np.ndarray":
            ry, rx = _rot_coord(dy, dx, k)
            return P(ry, rx)

        b, c = R(-1, 0), R(-1, 1)
        d, f = R(0, -1), R(0, 1)
        g, h_p = R(1, -1), R(1, 0)

        ef = _rgba_dist(e, f)
        eh = _rgba_dist(e, h_p)
        active = (b_cur > 0) & (ef >= _EQUAL_COLOR_TOLERANCE) & (eh >= _EQUAL_COLOR_TOLERANCE)
        if not np.any(active):
            continue

        fg = _rgba_dist(f, g)
        hc = _rgba_dist(h_p, c)
        have_shallow = (
            (_STEEP_DIRECTION_THRESHOLD * fg <= hc)
            & (_rgba_dist(e, g) >= _EQUAL_COLOR_TOLERANCE)
            & (_rgba_dist(d, g) >= _EQUAL_COLOR_TOLERANCE)
        )
        have_steep = (
            (_STEEP_DIRECTION_THRESHOLD * hc <= fg)
            & (_rgba_dist(e, c) >= _EQUAL_COLOR_TOLERANCE)
            & (_rgba_dist(b, c) >= _EQUAL_COLOR_TOLERANCE)
        )

        # Pick whichever neighbor (f or h) is perceptually closer to e.
        px = np.where((ef <= eh)[..., None], f, h_p)

        allow_line = (b_cur == 2) | (
            ~((_rgba_dist(e, b) < _EQUAL_COLOR_TOLERANCE) & (_rgba_dist(e, d) < _EQUAL_COLOR_TOLERANCE))
            | (_rgba_dist(f, c) < _EQUAL_COLOR_TOLERANCE)
            | (_rgba_dist(h_p, g) < _EQUAL_COLOR_TOLERANCE)
        )
        do_line = active & allow_line
        do_corner_only = active & (~allow_line)

        both = do_line & have_shallow & have_steep
        sh_only = do_line & have_shallow & (~have_steep)
        st_only = do_line & (~have_shallow) & have_steep
        diag = do_line & (~have_shallow) & (~have_steep)

        w22 = np.zeros((h, w), dtype=np.float32)
        w21 = np.zeros((h, w), dtype=np.float32)
        w12 = np.zeros((h, w), dtype=np.float32)
        w20 = np.zeros((h, w), dtype=np.float32)
        w02 = np.zeros((h, w), dtype=np.float32)

        w22 = np.where(both | sh_only | st_only, 1.0, w22)
        w21 = np.where(both | sh_only, 0.75, w21)
        w12 = np.where(both | st_only, 0.75, w12)
        w20 = np.where(both | sh_only, 0.25, w20)
        w02 = np.where(both | st_only, 0.25, w02)
        w12 = np.where(sh_only, 0.25, w12)
        w21 = np.where(st_only, 0.25, w21)

        w22 = np.where(diag, 0.875, w22)
        w21 = np.where(diag, 0.125, w21)
        w12 = np.where(diag, 0.125, w12)
        w22 = np.where(do_corner_only, 0.45, w22)

        for (sy, sx), wt in (
            ((2, 2), w22),
            ((2, 1), w21),
            ((1, 2), w12),
            ((2, 0), w20),
            ((0, 2), w02),
        ):
            if not np.any(wt > 0):
                continue
            ry, rx = _rot_subpixel(sy, sx, k)
            out[ry::3, rx::3] = _blend_premul(out[ry::3, rx::3], px, wt)

    return Image.fromarray(np.clip(np.round(out), 0, 255).astype(np.uint8), "RGBA")
