#!/usr/bin/env python3
# Copyright 2026 Snowrevery Team. All rights reserved.
# Use of this source code is governed by an Apache-2.0 license.

"""
Automated Product Hero Showcase Generator for Snowrevery.
1. Invokes the C++ 'render_hero_shot' binary under QT_QPA_PLATFORM=offscreen.
2. Applies multi-layer gaussian ambient shadow, subtle 1px border, and 10px rounded corners.
3. Outputs pristine PNG to docs/screenshot.png.
"""

import argparse
import os
import subprocess
from PIL import Image, ImageDraw, ImageFilter


def polish_screenshot(raw_path: str, out_path: str):
    raw = Image.open(raw_path).convert("RGBA")
    w, h = raw.size

    radius = 10
    mask = Image.new("L", (w, h), 0)
    draw = ImageDraw.Draw(mask)
    draw.rounded_rectangle((0, 0, w, h), radius=radius, fill=255)

    rounded_win = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    rounded_win.paste(raw, (0, 0), mask)

    border_draw = ImageDraw.Draw(rounded_win)
    border_draw.rounded_rectangle((0, 0, w - 1, h - 1), radius=radius, outline=(203, 213, 225, 220), width=1)

    padding = 48
    canvas_w = w + padding * 2
    canvas_h = h + padding * 2

    # Layer 1: Ambient deep shadow
    s1 = Image.new("RGBA", (canvas_w, canvas_h), (0, 0, 0, 0))
    s1_draw = ImageDraw.Draw(s1)
    s1_draw.rounded_rectangle((padding, padding + 16, padding + w, padding + h + 16), radius=radius + 2, fill=(15, 23, 42, 55))
    s1 = s1.filter(ImageFilter.GaussianBlur(radius=26))

    # Layer 2: Soft spread shadow
    s2 = Image.new("RGBA", (canvas_w, canvas_h), (0, 0, 0, 0))
    s2_draw = ImageDraw.Draw(s2)
    s2_draw.rounded_rectangle((padding, padding + 6, padding + w, padding + h + 6), radius=radius + 1, fill=(15, 23, 42, 45))
    s2 = s2.filter(ImageFilter.GaussianBlur(radius=10))

    # Layer 3: Crisp contact shadow
    s3 = Image.new("RGBA", (canvas_w, canvas_h), (0, 0, 0, 0))
    s3_draw = ImageDraw.Draw(s3)
    s3_draw.rounded_rectangle((padding, padding + 2, padding + w, padding + h + 2), radius=radius, fill=(15, 23, 42, 35))
    s3 = s3.filter(ImageFilter.GaussianBlur(radius=3))

    final_img = Image.alpha_composite(s1, s2)
    final_img = Image.alpha_composite(final_img, s3)
    final_img.paste(rounded_win, (padding, padding), rounded_win)

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    final_img.save(out_path, "PNG")
    print(f"Done! Final polished screenshot generated at: {out_path} ({final_img.size[0]}x{final_img.size[1]})")


def main():
    parser = argparse.ArgumentParser(description="Generate polished Snowrevery screenshots.")
    parser.add_argument("--lang", choices=["zh", "en", "all"], default="all", help="Language variant to capture")
    args = parser.parse_args()

    root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    build_dir = os.path.join(root, "build")
    bin_path = os.path.join(build_dir, "capture_real_search_screenshot")

    if not os.path.exists(bin_path):
        print("Building capture_real_search_screenshot first...")
        subprocess.check_call(["cmake", "-S", root, "-B", build_dir, "-DBUILD_TOOLS=ON"])
        subprocess.check_call(["cmake", "--build", build_dir, "--target", "capture_real_search_screenshot", "-j4"])

    targets = [("zh", "screenshot.png"), ("en", "screenshot_en.png")] if args.lang == "all" else [
        (args.lang, "screenshot_en.png" if args.lang == "en" else "screenshot.png")
    ]

    env = os.environ.copy()
    env["QT_QPA_PLATFORM"] = "offscreen"

    for lang, filename in targets:
        raw_path = f"/tmp/snowrevery_real_live_window_{lang}.png"
        out_path = os.path.join(root, "docs", filename)
        print(f"Running capture_real_search_screenshot ({lang}, offscreen)...")
        subprocess.check_call([bin_path, raw_path, "--lang", lang], env=env)
        print(f"Post-processing {filename} with multi-layer shadow and rounded corners...")
        polish_screenshot(raw_path, out_path)


if __name__ == "__main__":
    main()
