"""Build the Bili launcher tile and tintable 24px LVGL glyphs. Requires Pillow."""
from pathlib import Path
from math import cos, radians, sin
from PIL import Image, ImageDraw

component = Path(__file__).resolve().parents[1] / "overlay-apps/components/BiliBili"
scale = 8


class Glyph:
    def __init__(self):
        self.image = Image.new("L", (24 * scale, 24 * scale))
        self.draw = ImageDraw.Draw(self.image)

    def line(self, *points):
        xy = [(round(x*scale), round(y*scale)) for x, y in points]
        self.draw.line(xy, fill=255, width=2*scale, joint="curve")
        for x, y in (xy[0], xy[-1]):
            self.draw.ellipse((x-scale, y-scale, x+scale, y+scale), fill=255)

    def arc(self, x, y, rx, ry, a=0, b=360):
        steps = max(5, round(abs(b-a)/7))
        angles = (radians(a+(b-a)*i/steps) for i in range(steps+1))
        self.line(*[(x+rx*cos(t), y+ry*sin(t)) for t in angles])

    def box(self, x1, y1, x2, y2, r=2):
        self.draw.rounded_rectangle([int(v*scale) for v in (x1,y1,x2,y2)], radius=r*scale,
                                    outline=255, width=2*scale)


def masks():
    result = {}

    def icon(name):
        result[name] = g = Glyph()
        return g

    g = icon("tv")
    g.line((7,2),(11,6)); g.line((17,2),(13,6))
    g.box(2,6,22,20,4); g.line((7,20),(7,22)); g.line((17,20),(17,22))
    g.line((6.5,12.5),(9,11.5)); g.line((15,11.5),(17.5,12.5))
    g.line((10,15),(12,16),(14,15))
    g = icon("compass")
    g.arc(12,12,9,9); g.line((16.5,7.5),(13.5,13.5),(7.5,16.5),(10.5,10.5),(16.5,7.5))
    g = icon("person")
    g.arc(12,7.3,3.7,3.7); g.arc(12,20,8,6,180,360)
    g = icon("search")
    g.arc(10.5,10.5,6.5,6.5); g.line((15.5,15.5),(21,21))
    g = icon("refresh")
    g.arc(12,12,8,8,45,319); g.line((19,4),(19,8.5),(14.5,8.5))
    g = icon("back")
    g.line((15,4),(7,12),(15,20))
    g = icon("folder")
    g.line((3,8),(3,5),(10,5),(12.5,8),(20.5,8),(20.5,19),(3,19),(3,8),(10,8))
    g = icon("play")
    g.line((6,4),(20,12),(6,20),(6,4))
    g = icon("clock")
    g.arc(12,12,9,9); g.line((12,6),(12,12),(16,14))
    g = icon("bookmark")
    g.line((5,3.5),(19,3.5),(19,21),(12,16.5),(5,21),(5,3.5))
    g = icon("chat")
    g.line((4,4),(20,4),(21,6),(21,15),(19,17),(11,17),(6,21),(6,17),(3,17),(3,6),(4,4))
    g.line((7,9),(16.5,9)); g.line((7,12.5),(13,12.5))
    g = icon("share")
    g.line((3,19),(5,13),(9,10),(14,9),(14,4),(21,11),(14,17),(14,13),(9,13.5),(5,16),(3,19))
    g = icon("download")
    g.line((12,3),(12,15)); g.line((7.5,10.5),(12,15),(16.5,10.5))
    g.line((3.5,16),(3.5,20),(20.5,20),(20.5,16))
    g = icon("grid")
    for x in (3,13.5):
        for y in (3,13.5):
            g.box(x,y,x+7.5,y+7.5)
    g = icon("chart")
    g.line((3,20),(21,20)); g.line((6,16),(6,10)); g.line((12,16),(12,4)); g.line((18,16),(18,7))
    g = icon("pulse")
    g.line((2,13),(6.5,13),(10,5),(14,19),(17,11),(22,11))
    g = icon("calendar")
    g.box(3,5,21,21); g.line((3,10),(21,10)); g.line((8,3),(8,7)); g.line((16,3),(16,7))
    g.line((7,15),(10,15))
    g = icon("sliders")
    for y, knob in ((5,8),(12,16),(19,10)):
        g.line((3,y),(knob-2.5,y)); g.line((knob+2.5,y),(21,y)); g.arc(knob,y,2.4,2.4)
    g = icon("fire")
    g.line((12,2),(16,8),(16,11),(19,8),(21,13),(20,17),(17,20),(13,21),(8,20),(5,17),(4,13),
           (6,8),(8,11),(9,7),(12,2))
    g = icon("history")
    g.arc(12,12,8.5,8.5,204,505); g.line((3.2,5),(3.2,9.5),(7.5,9.5))
    g.line((12,7),(12,12),(16,14))
    g = icon("film")
    g.box(2.5,4,21.5,20); g.line((3,9),(21,9)); g.line((7,4.5),(9,8.5)); g.line((13,4.5),(15,8.5))
    g = icon("keys")
    g.box(2,5,22,19)
    for x in (6,10,14,18): g.line((x,9),(x,9.4))
    g.line((7,14),(17,14))
    return {name:g.image for name,g in result.items()}


def launcher(tv):
    size = 64
    tile = Image.new("RGBA", (size,size))
    mask = Image.new("L", (size*scale,size*scale))
    ImageDraw.Draw(mask).rounded_rectangle((0,0,size*scale-1,size*scale-1),radius=16*scale,fill=255)
    for y in range(size):
        for x in range(size):
            t = (x + 1.5*y)/(2.5*(size-1))
            tile.putpixel((x,y), (round(255-28*t), round(145-86*t), round(182-63*t), 255))
    tile.putalpha(mask.resize(tile.size,Image.Resampling.LANCZOS))
    face = Image.new("RGBA",(48,48),(255,255,255,0))
    face.putalpha(tv.resize(face.size,Image.Resampling.LANCZOS))
    tile.alpha_composite(face,(8,8))
    return tile.tobytes("raw","BGRA")


def descriptor(name, w, fmt, stride, pixels):
    rows = [",".join(f"0x{b:02x}" for b in pixels[i:i+24]) for i in range(0,len(pixels),24)]
    return (f"static const uint8_t {name}_pixels[] __attribute__((aligned(LV_DRAW_BUF_ALIGN))) = {{\n"
            + ",\n".join(rows) + "\n};\n"
            + f"const lv_image_dsc_t {name} = {{.header={{.magic=LV_IMAGE_HEADER_MAGIC,.cf=LV_COLOR_FORMAT_{fmt},"
            + f".w={w},.h={w},.stride={stride}}},.data_size=sizeof({name}_pixels),.data={name}_pixels}};\n")


if __name__ == "__main__":
    images = masks()
    output = ["/* SPDX-License-Identifier: Apache-2.0\n * Generated by scripts/generate_bili_icons.py */\n#include \"lvgl.h\"\n",
              descriptor("bili_icon",64,"ARGB8888",256,launcher(images["tv"]))]
    output += [descriptor("bili_glyph_"+name,24,"A8",24,im.resize((24,24),Image.Resampling.LANCZOS).tobytes())
               for name,im in images.items()]
    (component/"bili_icon.c").write_text("\n".join(output),encoding="utf8")
    api = ["// SPDX-License-Identifier: Apache-2.0", "// Generated by scripts/generate_bili_icons.py",
           "#pragma once", '#include "lvgl.h"', "LV_IMAGE_DECLARE(bili_icon);"]
    api += [f"LV_IMAGE_DECLARE(bili_glyph_{name});" for name in images]
    (component/"BiliIcons.h").write_text("\n".join(api)+"\n",encoding="utf8")
