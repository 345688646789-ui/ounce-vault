#!/usr/bin/env python3
"""Build a macOS .icns (PNG chunks ic07/ic08/ic09/ic10) from icon.jpg with rounded-square styling."""
import io, struct, sys
from PIL import Image, ImageDraw, ImageFilter

src, dst = sys.argv[1], sys.argv[2]
base = Image.open(src).convert("RGBA")

def rounded_icon(size):
    # macOS icon grid: the rounded square occupies ~80.5% of the canvas (824/1024), corner radius ~22.5% of it.
    canvas = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    body = int(round(size * 824 / 1024))
    off = (size - body) // 2
    radius = int(round(body * 0.225))
    ss = 4  # supersample mask for smooth edges
    mask = Image.new("L", (body * ss, body * ss), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, body * ss - 1, body * ss - 1], radius=radius * ss, fill=255)
    mask = mask.resize((body, body), Image.LANCZOS)
    art = base.resize((body, body), Image.LANCZOS)
    # soft shadow
    if size >= 64:
        shadow = Image.new("RGBA", (size, size), (0, 0, 0, 0))
        sh_mask = Image.new("L", (size, size), 0)
        sh_mask.paste(mask, (off, off + max(1, size // 100)))
        sh_mask = sh_mask.filter(ImageFilter.GaussianBlur(size * 0.012))
        shadow.putalpha(sh_mask.point(lambda v: int(v * 0.35)))
        canvas = Image.alpha_composite(canvas, shadow)
    canvas.paste(art, (off, off), mask)
    return canvas

chunks = [(b"ic07", 128), (b"ic08", 256), (b"ic09", 512), (b"ic10", 1024)]
body = b""
for tag, size in chunks:
    buf = io.BytesIO()
    rounded_icon(size).save(buf, format="PNG", optimize=True)
    png = buf.getvalue()
    body += tag + struct.pack(">I", len(png) + 8) + png
with open(dst, "wb") as f:
    f.write(b"icns" + struct.pack(">I", len(body) + 8) + body)
rounded_icon(512).save(dst + ".preview.png")
print("wrote", dst)
