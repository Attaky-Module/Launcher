#!/usr/bin/env python3
"""Regenerate include/attaky_logo.h from the canonical brand asset.

Usage:
    python3 support_files/gen_attaky_logo_header.py <brand-logo.png>

The source must be an RGBA PNG whose alpha channel carries the wordmark
(the Attaky brand wordmark). It is resized to 240px width, thresholded at
alpha>=128 and packed as XBM (LSB-first bits, byte-padded rows) -- the layout
tft->drawXBitmap() expects.
"""

import sys
from pathlib import Path

from PIL import Image

TARGET_W = 240

REPO = Path(__file__).resolve().parent.parent
DST = REPO / "include" / "attaky_logo.h"


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 1
    src = Path(sys.argv[1])
    im = Image.open(src)

    # Mask from the alpha channel (opaque = logo), downscaled with LANCZOS.
    alpha = im.getchannel("A")
    target_h = round(alpha.height * TARGET_W / alpha.width)
    mask = alpha.resize((TARGET_W, target_h), Image.LANCZOS)
    bits = mask.point(lambda v: 255 if v >= 128 else 0, mode="1")

    w, h = bits.size
    row_bytes = (w + 7) // 8
    data = bytearray(row_bytes * h)
    px = bits.load()
    set_bits = 0
    for y in range(h):
        for x in range(w):
            if px[x, y]:
                # XBM packing (what tft->drawXBitmap expects): LSB-first bits,
                # rows padded to a byte boundary.
                data[y * row_bytes + (x >> 3)] |= 1 << (x & 7)
                set_bits += 1

    print(f"{w}x{h}, row_bytes={row_bytes}, bytes={len(data)}, "
          f"set_bits={set_bits} ({100.0 * set_bits / (w * h):.1f}%)")

    with DST.open("w") as f:
        f.write("// Attaky brand wordmark as a 1-bit bitmap, generated offline from the\n")
        f.write("// canonical brand asset with support_files/gen_attaky_logo_header.py\n")
        f.write(f"// (alpha channel -> LANCZOS resize -> 128 threshold -> XBM bit packing:\n")
        f.write(f"// LSB-first, byte-padded rows). {w}x{h}, rows padded to {row_bytes} bytes.\n")
        f.write("#ifndef ATTAKY_LOGO_H\n#define ATTAKY_LOGO_H\n\n")
        f.write("#include <Arduino.h>\n\n")
        f.write(f"#define ATTAKY_LOGO_W {w}\n#define ATTAKY_LOGO_H {h}\n\n")
        f.write("static const uint8_t ATTAKY_LOGO_BITMAP[] = {\n    ")
        for i, b in enumerate(data):
            f.write(f"0x{b:02X},")
            if (i + 1) % 24 == 0:
                f.write("\n    ")
        f.write("\n};\n\n#endif // ATTAKY_LOGO_H\n")
    print("written:", DST)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
