#!/usr/bin/env python3
"""Pixel-exact PNG comparison for LGPU golden checks.

    pngcmp.py <A> <B>

Each side is either a PNG file or a raw-RGBA region inside a trace,
written as <file.lgpu>:<region-name> (the region's bytes are taken as
RGBA, row-major, top row first; its dimensions are taken from the
other side, which must be a PNG).

Prints both sizes, the mismatched pixel count, and the max per-channel
delta. Exit status 0 iff the pixels are identical.

The PNG decoder is stdlib-only (zlib) and intentionally minimal:
8-bit, non-interlaced, color types 0/2/3/4/6 — enough for the demo and
golden images, which are produced by stb_image_write.
"""

import struct
import sys
import zlib

PNG_SIG = b"\x89PNG\r\n\x1a\n"
_CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}


def decode_png(data):
    """Decode PNG bytes to (width, height, rgba_bytes). Raises ValueError
    on anything outside the supported subset."""
    if data[:8] != PNG_SIG:
        raise ValueError("not a PNG file")
    pos = 8
    idat = bytearray()
    plte = None
    trns = None
    width = height = bit_depth = color_type = interlace = None
    while pos < len(data):
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        ctype = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            (width, height, bit_depth, color_type, _comp, _filt,
             interlace) = struct.unpack(">IIBBBBB", chunk)
        elif ctype == b"PLTE":
            plte = chunk
        elif ctype == b"tRNS":
            trns = chunk
        elif ctype == b"IDAT":
            idat += chunk
        elif ctype == b"IEND":
            break
    if width is None:
        raise ValueError("no IHDR")
    if bit_depth != 8:
        raise ValueError(f"unsupported bit depth {bit_depth} (only 8)")
    if interlace != 0:
        raise ValueError("interlaced PNGs not supported")
    if color_type not in _CHANNELS:
        raise ValueError(f"unsupported color type {color_type}")

    nch = _CHANNELS[color_type]
    bpp = nch  # bytes per pixel at bit depth 8
    stride = width * bpp
    raw = zlib.decompress(bytes(idat))
    expected = (stride + 1) * height
    if len(raw) < expected:
        raise ValueError(f"short image data: {len(raw)} < {expected}")

    # Undo per-scanline filtering.
    out = bytearray(height * stride)
    prev = bytearray(stride)
    p = 0
    for y in range(height):
        filt = raw[p]
        p += 1
        line = bytearray(raw[p:p + stride])
        p += stride
        if filt == 0:    # None
            pass
        elif filt == 1:  # Sub
            for i in range(bpp, stride):
                line[i] = (line[i] + line[i - bpp]) & 0xFF
        elif filt == 2:  # Up
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif filt == 3:  # Average
            for i in range(stride):
                left = line[i - bpp] if i >= bpp else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif filt == 4:  # Paeth
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pred = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pred) & 0xFF
        else:
            raise ValueError(f"unknown filter type {filt}")
        out[y * stride:(y + 1) * stride] = line
        prev = line

    # Expand to RGBA.
    rgba = bytearray(width * height * 4)
    for i in range(width * height):
        px = out[i * bpp:(i + 1) * bpp]
        o = i * 4
        if color_type == 6:
            rgba[o:o + 4] = px
        elif color_type == 2:
            rgba[o:o + 3] = px
            rgba[o + 3] = 255
        elif color_type == 0:
            rgba[o] = rgba[o + 1] = rgba[o + 2] = px[0]
            rgba[o + 3] = 255
        elif color_type == 4:
            rgba[o] = rgba[o + 1] = rgba[o + 2] = px[0]
            rgba[o + 3] = px[1]
        elif color_type == 3:
            idx = px[0]
            rgba[o:o + 3] = plte[idx * 3:idx * 3 + 3]
            rgba[o + 3] = trns[idx] if trns and idx < len(trns) else 255
    return width, height, bytes(rgba)


def load_side(spec):
    """Load one comparison side -> (width, height, rgba_bytes, label).
    For a trace region the dimensions are unknown here (None, None)."""
    if ".lgpu:" in spec:
        path, region_name = spec.split(".lgpu:", 1)
        path += ".lgpu"
        sys.path.insert(0, _trace_dir())
        import lgpu_trace
        trace = lgpu_trace.read_trace(path)
        region = trace.region(region_name)
        if region is None:
            raise ValueError(f"region {region_name!r} not in {path}")
        return None, None, region["data"], f"{spec} (raw RGBA)"
    with open(spec, "rb") as f:
        w, h, rgba = decode_png(f.read())
    return w, h, rgba, spec


def _trace_dir():
    import os
    return os.path.join(os.path.dirname(os.path.abspath(__file__)), "trace")


def compare(a, b):
    """Compare two (w, h, rgba) images -> (mismatched_pixels, max_delta)."""
    (wa, ha, pa), (wb, hb, pb) = a, b
    if (wa, ha) != (wb, hb):
        raise ValueError(f"size mismatch: {wa}x{ha} vs {wb}x{hb}")
    mismatched = 0
    max_delta = 0
    for i in range(0, len(pa), 4):
        if pa[i:i + 4] != pb[i:i + 4]:
            mismatched += 1
            for c in range(4):
                d = abs(pa[i + c] - pb[i + c])
                if d > max_delta:
                    max_delta = d
    return mismatched, max_delta


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    sides = [load_side(argv[1]), load_side(argv[2])]
    # A trace-region side borrows its dimensions from the PNG side.
    dims = [(w, h) for (w, h, _d, _l) in sides if w is not None]
    if not dims:
        print("error: at least one side must be a PNG (for dimensions)")
        return 2
    w, h = dims[0]
    images = []
    for (sw, sh, data, label) in sides:
        if sw is None:
            if len(data) != w * h * 4:
                print(f"error: {label}: {len(data)} bytes, expected "
                      f"{w * h * 4} for {w}x{h} RGBA")
                return 2
            sw, sh = w, h
        images.append((sw, sh, data))
        print(f"{label}: {sw}x{sh}")
    try:
        mismatched, max_delta = compare(images[0], images[1])
    except ValueError as e:
        print(f"error: {e}")
        return 1
    print(f"mismatched pixels: {mismatched} / {w * h}")
    print(f"max per-channel delta: {max_delta}")
    if mismatched == 0:
        print("IDENTICAL")
        return 0
    print("DIFFERENT")
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
