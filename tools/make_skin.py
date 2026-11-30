#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""make_skin.py - draws Terrarium's touch UI for the MPC into skins/ (and preview/*.png to look at).

    python3 tools/make_skin.py          (after a native build: reads build/params.json)

The look: a granular looper pedal seen from above. An off-white enclosure with dark navy silk-screen and grey
secondary legends; two rows of four black knobs with light grey caps; the TIME knob in a ring of blue lights for
its subdivision; SELECT/SHIFT with its SUBDIV and TEMPO lights; on the right the preset selector, a big knob among
four outlined families of effects, each effect with its light; the four variation lights A B C D in the middle;
the PHRASE LOOPER box; three chrome footswitches on a line, the Terrarium dome (an original emblem) between the
first two.

Pages (function keys):
  F1 PANEL, SHIFT   the pedal; (F1 again) the same with SHIFT held: the knobs' second functions
  F2 LOOPER         the phrase looper's keys, switches and knobs
  F3 SETUP          bypass style, the looper's fades and order (the pedal's global configuration)
On PANEL and SHIFT the first Q-Link bank is the top row of knobs, the second the bottom row, the third the
selector.

Needs Pillow. The JSON writer follows Felis's tools/make_skin.py (same author); the format: docs/ui-reference.md
of the MPC Plugin SDK.
"""

import json
import math
import os
import random

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "skins")
PREVIEW = os.path.join(ROOT, "preview")
SS = 2                       # supersampling of the page pictures
W, H = 1280, 628
FRAMES = 121

# colours
BACK = (20, 22, 28)          # around the enclosure
BODY = (232, 235, 238)
BODY_DARK = (214, 218, 223)
INK = (30, 36, 52)           # the silk-screen
GREY = (132, 140, 154)       # second functions
LINE = (44, 50, 66)
AMBER = (255, 176, 40)
BLUE = (70, 150, 235)
PURPLE = (150, 90, 190)
FOCUS = (40, 120, 230)


# ------------------------------------------------------------------------------------------------ layout
KX = [118, 268, 418, 568]    # the knobs' columns
KY = [106, 278]              # their rows
KNOB = 84
# (param, second function's param, column, row, name, second function's name)
KNOBS = [
    ("Activity", None, 0, 0, "ACTIVITY", ""),
    ("Shape", "Mod Freq", 1, 0, "SHAPE", "MOD FREQ"),
    ("Filter", "Resonance", 2, 0, "FILTER", "RESONANCE"),
    ("Mix", "Effect Volume", 3, 0, "MIX", "EFFECT VOLUME"),
    ("Time", "Loop Speed", 0, 1, "TIME", ""),
    ("Repeats", "Mod Depth", 1, 1, "REPEATS", "MOD DEPTH"),
    ("Space", "Reverb Time", 2, 1, "SPACE", "REVERB TIME"),
    ("Loop Level", "Fade Time", 3, 1, "LOOP LEVEL", "FADE TIME"),
]
SEL = (930, 186)             # the preset selector
SEL_KNOB = 92
FAMILIES = [
    # title, box, effects (index, name), LEDs on the left or the right
    ("MICRO LOOP", (688, 58, 858, 174), [(0, "MOSAIC"), (1, "SEQ"), (2, "GLIDE")], "left"),
    ("GRANULES", (1002, 58, 1172, 174), [(3, "HAZE"), (4, "TUNNEL"), (5, "STRUM")], "right"),
    ("GLITCH", (688, 200, 858, 316), [(6, "BLOCKS"), (7, "INTERRUPT"), (8, "ARP")], "left"),
    ("MULTIDELAY", (1002, 200, 1172, 286), [(9, "PATTERN"), (10, "WARP")], "right"),
]
LIGHTS_X = [582, 621, 660, 699]
LIGHTS_Y = 428
LIGHT_W, LIGHT_H = 30, 50
LOOPER_BOX = [(776, 344), (1172, 344), (1172, 472), (930, 472), (910, 452), (776, 452)]
SWITCH_Y = 566
SWITCH_X = [118, 640, 1160]


# ------------------------------------------------------------------------------------------------ JSON helpers
class O(list):
    pass


def obj(*pairs):
    return O(pairs)


def dumps(o):
    if isinstance(o, O):
        return "{" + ", ".join(json.dumps(k) + ": " + dumps(v) for k, v in o) + "}"
    if isinstance(o, (list, tuple)):
        return "[" + ", ".join(dumps(v) for v in o) + "]"
    return json.dumps(o)


def argb(rgb, a=255):
    return "%02x%02x%02x%02x" % (a, rgb[0], rgb[1], rgb[2])


TRANSPARENT = obj(("version", 1), ("focussed", obj(("version", 1), ("colour", "0"), ("image", ""))),
                  ("unfocussed", obj(("version", 1), ("colour", "0"), ("image", ""))))


def bounds(rect, focus="No", invalid="Show", when="Always", cond=None):
    items = [("version", 2 if cond else 1), ("acceptsHWFocus", focus), ("showWhenDataModelInvalid", invalid),
             ("whenVisible", when), ("boundsType", "Absolute"), ("bounds", "%g %g %g %g" % tuple(round(v) for v in rect))]
    if cond:
        items.append(("additionalInvalidatingHandles", [cond]))
    return obj(*items)


def entry(name, typ, data, rect, remap=None, **kw):
    return obj(("version", 2),
               ("componentData", obj(("version", 1), ("name", name), ("type", typ), ("data", data))),
               ("handle remapping", obj(("version", 1), ("map", [obj(("key", k), ("value", v)) for k, v in (remap or [])]))),
               ("bounds", bounds(rect, **kw)))


def action(on, handler, extra=""):
    return obj(("version", 1), ("onAction", on), ("handler", handler), ("handleName", "Data"), ("additionalData", extra))


def component(children, overlay=None, qlink=True):
    acts = [action("Mouse Down", "Q-Link")] if qlink else []
    if overlay:
        acts += [action("Double Click", "Show Overlay", overlay), action("Enter Pressed", "Show Overlay", overlay)]
    return obj(("version", 2), ("actions", acts), ("backgroundData", TRANSPARENT), ("ignoreMousePresses", False),
               ("disableCoarseDataWheel", False), ("componentsData", children))


def text_style(height, colour, just, style="SemiBold", case="Original"):
    return obj(("version", 1), ("font", obj(("version", 1), ("name", "Titillium Web"), ("style", style), ("height", float(height)))),
               ("colour", colour), ("justification", just), ("case", case))


def label(kind, rect, height, colour, just, style="SemiBold"):
    data = O([("version", 1), ("textStyle", text_style(height, colour, just, style)), ("type", kind), ("handleName", "Data")])
    return entry(kind.lower(), "Label", data, rect)


PREV_COND = []


def image(name, file, rect, cond=None):
    if cond:
        PREV_COND.append((file, rect, cond))
    return entry(name, "Image", obj(("version", 2), ("imageType", "Regular"), ("colour", "0"), ("image", file)), rect, cond=cond)


def focus_ring(w, h):
    return entry("focus", "Focus", obj(("version", 1), ("backgroundColour", "1a2878e6"), ("outlineColour", argb(FOCUS)),
                                       ("backgroundInset", 2.0), ("outlineThickness", 2.0)),
                 (0, 0, w, h), when="WhenFocussed")


def knob_overlay(polarity):
    focus_lost = [obj(("version", 1), ("onAction", "Focus Lost"), ("handler", "Focus Lost"), ("handleName", "Focus Lost"), ("additionalData", ""))]
    data = O([("version", 2), ("version", 1), ("actions", focus_lost), ("overlayType", "Knob With Header"), ("scaleType", "Linear"),
              ("polarityType", polarity), ("showMinusSign", True), ("handleName", "Data")])
    dark = obj(("version", 1), ("focussed", obj(("version", 1), ("colour", "ff1e1d1e"), ("image", ""))),
               ("unfocussed", obj(("version", 1), ("colour", "ff1e1d1e"), ("image", ""))))
    return obj(("version", 2), ("actions", []), ("backgroundData", dark), ("ignoreMousePresses", True), ("disableCoarseDataWheel", False),
               ("componentsData", [entry("overlay", "KnobOverlay", data, (0, 0, 1280, 800))]))


def film(name, strip, frames, rect):
    return entry(name, "Knob", obj(("version", 2), ("knobType", "FilmStrip"), ("filmStrip", strip), ("numFrames", frames),
                                   ("invert", False), ("handleName", "Data")), rect)


def button(name, on, off, k, n, rect):
    return entry(name, "Button", obj(("version", 2), ("onImage", on), ("offImage", off), ("buttonId", k),
                                     ("numButtonsInGroup", n), ("handleName", "Data"), ("gestureBehaviour", "Instant")), rect)


# ------------------------------------------------------------------------------------------------ drawing
def pil():
    global Image, ImageDraw, ImageFont, ImageFilter
    from PIL import Image, ImageDraw, ImageFont, ImageFilter  # noqa: F401


def font_path(kind):
    base = "/usr/share/fonts/truetype/"
    cands = {"black": [base + "roboto/unhinted/RobotoTTF/Roboto-Black.ttf", base + "dejavu/DejaVuSans-Bold.ttf"],
             "bold": [base + "roboto/unhinted/RobotoTTF/Roboto-Bold.ttf", base + "dejavu/DejaVuSans-Bold.ttf"],
             "medium": [base + "roboto/unhinted/RobotoTTF/Roboto-Medium.ttf", base + "dejavu/DejaVuSans.ttf"],
             "cond": [base + "roboto/unhinted/RobotoCondensed-Bold.ttf", base + "dejavu/DejaVuSansCondensed-Bold.ttf"]}[kind]
    for p in cands:
        if os.path.isfile(p):
            return p
    raise SystemExit("make_skin.py: no TrueType font found (install fonts-roboto or fonts-dejavu)")


_fonts = {}


def font(kind, size, scale=SS):
    k = (kind, int(round(size * scale)))
    if k not in _fonts:
        _fonts[k] = ImageFont.truetype(font_path(kind), k[1])
    return _fonts[k]


def sc(*v):
    return tuple(int(round(x * SS)) for x in v)


def text(d, x, y, t, size, col=INK, kind="black", anchor="mm", spacing=0.0):
    """a text at (x, y) in page pixels; spacing: extra space between letters (a fraction of the size)"""
    f = font(kind, size)
    if not spacing:
        d.text(sc(x, y), t, font=f, fill=col + (255,), anchor=anchor)
        return
    widths = [d.textlength(ch, font=f) / SS for ch in t]
    total = sum(widths) + spacing * size * (len(t) - 1)
    x0 = x - total / 2 if anchor[0] == "m" else (x - total if anchor[0] == "r" else x)
    for ch, w in zip(t, widths):
        d.text(sc(x0, y), ch, font=f, fill=col + (255,), anchor="l" + anchor[1])
        x0 += w + spacing * size


def angle_of(v):
    return math.radians(-150.0 + 300.0 * v)


def on_circle(cx, cy, r, v):
    a = angle_of(v)
    return cx + r * math.sin(a), cy - r * math.cos(a)


def body_col(y):
    t = (y - 6) / (H - 12)
    return tuple(int(BODY[i] + (BODY_DARK[i] - BODY[i]) * t * 0.8) for i in range(3))


def enclosure(img):
    """the pedal's top: off-white, a soft light from the top left, a darker rim"""
    d = ImageDraw.Draw(img)
    d.rectangle((0, 0, img.size[0], img.size[1]), fill=BACK + (255,))
    x0, y0, x1, y1 = 6, 6, W - 6, H - 6
    body = Image.new("RGBA", img.size, (0, 0, 0, 0))
    bd = ImageDraw.Draw(body)
    for y in range(int(y0 * SS), int(y1 * SS)):
        t = (y / SS - y0) / (y1 - y0)
        c = tuple(int(BODY[i] + (BODY_DARK[i] - BODY[i]) * t * 0.8) for i in range(3))
        bd.line((x0 * SS, y, x1 * SS, y), fill=c + (255,))
    mask = Image.new("L", img.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle(sc(x0, y0, x1, y1), radius=int(22 * SS), fill=255)
    img.paste(body, (0, 0), mask)
    rnd = random.Random(3)
    px = img.load()
    for _ in range(int(W * H * 0.35)):                          # a fine powder coat
        x, y = rnd.randrange(int(x0 * SS) + 4, int(x1 * SS) - 4), rnd.randrange(int(y0 * SS) + 4, int(y1 * SS) - 4)
        v = rnd.randint(-4, 3)
        r, g, b, a = px[x, y]
        px[x, y] = (max(0, min(255, r + v)), max(0, min(255, g + v)), max(0, min(255, b + v)), a)
    d = ImageDraw.Draw(img)
    d.rounded_rectangle(sc(x0, y0, x1, y1), radius=int(22 * SS), outline=(170, 176, 186, 255), width=int(2 * SS))
    d.rounded_rectangle(sc(x0 + 3, y0 + 3, x1 - 3, y1 - 3), radius=int(19 * SS), outline=(250, 251, 252, 255), width=SS)


def ticks(d, cx, cy, r0, r1, n=11, col=INK, w=1.6):
    for k in range(n):
        a = angle_of(k / (n - 1))
        d.line(sc(cx + r0 * math.sin(a), cy - r0 * math.cos(a), cx + r1 * math.sin(a), cy - r1 * math.cos(a)),
               fill=col + (255,), width=max(1, int(w * SS)))


def shape_icon(d, kind, x, y, s, col=INK):
    """the envelope shapes: flat, swell, arch, fade"""
    w, h = s * 1.3, s * 0.8
    x0, x1, y0, y1 = x - w / 2, x + w / 2, y - h / 2, y + h / 2
    if kind == 0:
        pts = [(x0, y1), (x0 + w * 0.1, y0), (x1 - w * 0.1, y0), (x1, y1)]
    elif kind == 1:
        pts = [(x0, y1)] + [(x0 + w * t / 10, y1 - h * (t / 10) ** 2) for t in range(1, 11)] + [(x1, y1)]
    elif kind == 2:
        pts = [(x0 + w * t / 16, y1 - h * math.sin(math.pi * t / 16)) for t in range(17)]
    else:
        pts = [(x0, y1), (x0, y0)] + [(x0 + w * t / 10, y1 - h * (1 - t / 10) ** 2) for t in range(1, 11)]
    d.line([sc(*p) for p in pts], fill=col + (255,), width=max(1, int(1.8 * SS)), joint="curve")


def led_image(path, r, colour, lit, ring=False):
    """a round light, lit (a glow) or off (dark, a little of its colour)"""
    S4 = 4
    N = int((r * 4 + 8) * S4)
    c = N / 2
    im = Image.new("RGBA", (N, N), colour + (0,))
    d = ImageDraw.Draw(im)
    R = r * S4
    if lit:
        glow = Image.new("RGBA", (N, N), colour + (0,))
        ImageDraw.Draw(glow).ellipse((c - R * 1.45, c - R * 1.45, c + R * 1.45, c + R * 1.45), fill=colour + (140,))
        im.alpha_composite(glow.filter(ImageFilter.GaussianBlur(R * 0.35)))
        d = ImageDraw.Draw(im)
        d.ellipse((c - R, c - R, c + R, c + R), fill=tuple(min(255, int(v * 0.85 + 60)) for v in colour) + (255,))
        d.ellipse((c - R * 0.55, c - R * 0.55, c + R * 0.55, c + R * 0.55), fill=(255, 250, 235, 230))
    elif ring:
        d.ellipse((c - R, c - R, c + R, c + R), outline=(110, 116, 130, 255), width=int(1.4 * S4))
    else:
        dark = tuple(int(0.8 * a + 0.2 * b) for a, b in zip((44, 40, 66), colour))
        d.ellipse((c - R, c - R, c + R, c + R), fill=dark + (255,), outline=(70, 74, 90, 255), width=S4)
        d.ellipse((c - R * 0.5, c - R * 0.62, c, c - R * 0.15), fill=(255, 255, 255, 60))
    size = int(N / S4)
    im.resize((size, size), Image.LANCZOS).save(path)
    return size


def knob_strip(size, ring=None):
    """knob_<size>.png: a black knurled knob with a light grey cap and a white line on its skirt, turned through
    300 degrees; ring: the TIME knob's ring of blue lights (radius), lit up to the pointer"""
    name = "knob_%d%s.png" % (size, "_ring" if ring else "")
    path = os.path.join(OUT, name)
    full = int(2 * ring + 10) if ring else size
    if os.path.exists(path):
        return name, full
    S4 = 3
    N = full * S4
    c = N / 2
    R = size * S4 * 0.47
    body = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    sh = Image.new("L", (N, N), 0)
    ImageDraw.Draw(sh).ellipse((c - R + R * 0.06, c - R + R * 0.12, c + R + R * 0.06, c + R + R * 0.12), fill=150)
    sh = sh.filter(ImageFilter.GaussianBlur(R * 0.08))
    body.paste((20, 22, 30, 255), (0, 0), sh)
    d = ImageDraw.Draw(body)
    n = 40                                                     # the knurled skirt
    for i in range(n):
        a0 = 360.0 * i / n
        facing = math.cos(math.radians(a0 - 315))
        v = int(max(10, min(70, 30 + 22 * facing)))
        pts = [(c, c)] + [(c + R * math.sin(math.radians(a0 + t * 9.0 / 6)), c - R * math.cos(math.radians(a0 + t * 9.0 / 6))) for t in range(7)]
        d.polygon(pts, fill=(v, v, v + 4, 255))
    r2 = R * 0.72                                              # the cap: light grey, a soft dome
    cap = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    cp = cap.load()
    for y in range(int(c - r2) - 1, int(c + r2) + 2):
        for x in range(int(c - r2) - 1, int(c + r2) + 2):
            dx, dy = (x + 0.5 - c) / r2, (y + 0.5 - c) / r2
            rr = dx * dx + dy * dy
            if rr > 1.0:
                continue
            v = 196 + 34 * max(0.0, -(dx + dy) * 0.6) * (1 - rr) - 22 * rr
            edge = 1.0 if rr < 0.95 else max(0.0, (1.0 - rr) / 0.05)
            cp[x, y] = (int(v), int(v + 2), int(v + 7), int(255 * edge))
    body.alpha_composite(cap)
    strip = Image.new("RGBA", (full, full * FRAMES), (0, 0, 0, 0))
    for f in range(FRAMES):
        v = f / (FRAMES - 1.0)
        ang = angle_of(v)
        im = Image.new("RGBA", (N, N), (0, 0, 0, 0))
        dd = ImageDraw.Draw(im)
        if ring:
            rr0, rr1 = ring * S4 - 9 * S4, ring * S4
            segs = 30
            for k in range(segs):
                t0, t1 = k / segs, (k + 0.78) / segs
                lit = t1 <= v + 1e-6
                col = BLUE + (255,) if lit else (196, 206, 222, 255)
                a0, a1 = -150 + 300 * t0, -150 + 300 * t1
                pts = [(c + rr1 * math.sin(math.radians(a)), c - rr1 * math.cos(math.radians(a))) for a in (a0, (a0 + a1) / 2, a1)]
                pts += [(c + rr0 * math.sin(math.radians(a)), c - rr0 * math.cos(math.radians(a))) for a in (a1, (a0 + a1) / 2, a0)]
                dd.polygon(pts, fill=col)
            if v > 0:
                glow = im.filter(ImageFilter.GaussianBlur(3 * S4))
                im = Image.alpha_composite(glow, im)
                dd = ImageDraw.Draw(im)
        im.alpha_composite(body)
        dd = ImageDraw.Draw(im)
        dd.line([(c + R * 0.74 * math.sin(ang), c - R * 0.74 * math.cos(ang)), (c + R * 0.99 * math.sin(ang), c - R * 0.99 * math.cos(ang))],
                fill=(250, 250, 250, 255), width=int(R * 0.09))
        dd.line([(c + R * 0.4 * math.sin(ang), c - R * 0.4 * math.cos(ang)), (c + R * 0.68 * math.sin(ang), c - R * 0.68 * math.cos(ang))],
                fill=(120, 126, 140, 255), width=int(R * 0.05))
        strip.paste(im.resize((full, full), Image.LANCZOS), (0, f * full))
    strip.save(path, optimize=True)
    return name, full


def footswitch_images(size):
    """a chrome stomp switch: a hex nut, a domed button; pressed: a little darker and lower"""
    names = []
    for pressed in (False, True):
        name = "footswitch_%d%s.png" % (size, "_down" if pressed else "")
        names.append(name)
        S4 = 4
        N = size * S4
        c = N / 2
        im = Image.new("RGBA", (N, N), (0, 0, 0, 0))
        sh = Image.new("L", (N, N), 0)
        ImageDraw.Draw(sh).ellipse((c - N * 0.44, c - N * 0.38, c + N * 0.48, c + N * 0.5), fill=120)
        im.paste((20, 22, 30, 255), (0, 0), sh.filter(ImageFilter.GaussianBlur(N * 0.04)))
        d = ImageDraw.Draw(im)
        R = N * 0.40
        hexp = [(c + R * math.cos(math.radians(30 + 60 * k)), c + R * math.sin(math.radians(30 + 60 * k))) for k in range(6)]
        d.polygon(hexp, fill=(150, 154, 162, 255), outline=(90, 94, 104, 255))
        for k in range(6):                                     # the nut's faces, lit from the top left
            p0, p1 = hexp[k], hexp[(k + 1) % 6]
            mid = math.radians(60 + 60 * k)
            lit = 0.75 + 0.3 * math.cos(mid - math.radians(225))
            col = tuple(min(255, int(v * lit)) for v in (170, 174, 182))
            d.polygon([(c, c), p0, p1], fill=col + (255,))
        R2 = N * 0.27
        for k in range(24, 0, -1):                             # the domed button
            t = k / 24
            v = int((180 if not pressed else 150) + 70 * (1 - t))
            off = (1 - t) * N * 0.05
            d.ellipse((c - R2 * t - off, c - R2 * t - off, c + R2 * t - off, c + R2 * t - off), fill=(v, v, min(255, v + 6), 255))
        d.ellipse((c - R2, c - R2, c + R2, c + R2), outline=(100, 104, 112, 255), width=S4)
        im.resize((size, size), Image.LANCZOS).save(os.path.join(OUT, name))
    return names


def light_images(w, h):
    """the variation lights: tall rounded bars, amber when chosen, a cool white otherwise"""
    out = []
    for name, col, core in (("light_on.png", AMBER, (255, 236, 190)), ("light_off.png", (170, 210, 245), (240, 248, 255))):
        S4 = 4
        pad = 16
        N = ((w + 2 * pad) * S4, (h + 2 * pad) * S4)
        im = Image.new("RGBA", N, col + (0,))
        glow = Image.new("RGBA", N, col + (0,))
        ImageDraw.Draw(glow).rounded_rectangle((pad * S4 - 6 * S4, pad * S4 - 6 * S4, (pad + w) * S4 + 6 * S4, (pad + h) * S4 + 6 * S4),
                                               radius=10 * S4, fill=col + (140,))
        im.alpha_composite(glow.filter(ImageFilter.GaussianBlur(5 * S4)))
        d = ImageDraw.Draw(im)
        d.rounded_rectangle((pad * S4, pad * S4, (pad + w) * S4, (pad + h) * S4), radius=6 * S4, fill=col + (255,))
        d.rounded_rectangle(((pad + 4) * S4, (pad + 4) * S4, (pad + w - 4) * S4, (pad + h - 4) * S4), radius=4 * S4, fill=core + (255,))
        im.resize((w + 2 * pad, h + 2 * pad), Image.LANCZOS).save(os.path.join(OUT, name))
        out.append(name)
    return out, 16


def halo_image(name, r, colour):
    """a ring of light round the looper's button: its state"""
    S4 = 4
    N = int((r * 2 + 16) * S4)
    c = N / 2
    im = Image.new("RGBA", (N, N), colour + (0,))
    ring = Image.new("RGBA", (N, N), colour + (0,))
    ImageDraw.Draw(ring).ellipse((c - r * S4, c - r * S4, c + r * S4, c + r * S4), outline=colour + (255,), width=int(5 * S4))
    im.alpha_composite(ring.filter(ImageFilter.GaussianBlur(3 * S4)))
    im.alpha_composite(ring)
    size = int(N / S4)
    im.resize((size, size), Image.LANCZOS).save(os.path.join(OUT, name))
    return size


def key_image(name, w, h, caption, lit, colour=(60, 66, 84)):
    """a rubber key with its caption (the LOOPER page)"""
    S4 = 4
    im = Image.new("RGBA", (w * S4, h * S4), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    top = tuple(min(255, int(v * 1.25 + 20)) for v in colour) if lit else (246, 247, 249)
    bot = colour if lit else (214, 218, 224)
    for y in range(h * S4):
        t = y / (h * S4)
        d.line((0, y, w * S4, y), fill=tuple(int(top[i] + (bot[i] - top[i]) * t) for i in range(3)) + (255,))
    mask = Image.new("L", im.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle((S4, S4, w * S4 - S4, h * S4 - S4), radius=10 * S4, fill=255)
    out = Image.new("RGBA", im.size, (0, 0, 0, 0))
    out.paste(im, (0, 0), mask)
    d = ImageDraw.Draw(out)
    d.rounded_rectangle((S4, S4, w * S4 - S4, h * S4 - S4), radius=10 * S4, outline=(120, 126, 140, 255), width=int(1.5 * S4))
    lines = caption.split("\n")
    f = ImageFont.truetype(font_path("black"), int(min(h * 0.3, 22) * S4))
    for i, ln in enumerate(lines):
        yy = h * S4 / 2 + (i - (len(lines) - 1) / 2) * h * 0.32 * S4
        d.text((w * S4 / 2, yy), ln, font=f, fill=((255, 255, 255) if lit else INK) + (255,), anchor="mm")
    out.resize((w, h), Image.LANCZOS).save(os.path.join(OUT, name))


def dome(d, x, y, s):
    """Terrarium's emblem: a glass dome on a base, bands of colour inside (soil, moss, leaves, light)"""
    bands = [(214, 92, 52), (238, 160, 48), (120, 186, 72), (48, 160, 150), (64, 120, 210)]
    w = s * 1.6
    for i, col in enumerate(bands):                             # inside: the bands, clipped to the dome
        t0, t1 = i / len(bands), (i + 1) / len(bands)
        ya, yb = y - s * (1 - t0) * 0.0 + s * 0.0, 0
        y_hi = y + s * 0.15 - s * 1.05 * t1
        y_lo = y + s * 0.15 - s * 1.05 * t0
        for yy in range(int(y_hi * SS), int(y_lo * SS) + 1):
            py = yy / SS
            u = (y + s * 0.15 - py) / (s * 1.05)              # 0 at the base, 1 at the top
            half = w / 2 * math.sqrt(max(0.0, 1 - max(0.0, u - 0.35) ** 2 / 0.65 ** 2)) * 0.86
            d.line((int((x - half) * SS), yy, int((x + half) * SS), yy), fill=col + (255,))
    # the glass: an outline, a highlight
    pts = []
    for k in range(41):
        u = k / 40
        if u < 0.35:
            half = w / 2 * 0.9
        else:
            half = w / 2 * 0.9 * math.sqrt(max(0.0, 1 - (u - 0.35) ** 2 / 0.65 ** 2))
        pts.append((x - half, y + s * 0.15 - s * 1.1 * u))
    pts2 = [(2 * x - px, py) for px, py in reversed(pts)]
    d.line([sc(*p) for p in pts + pts2], fill=INK + (255,), width=max(1, int(s * 0.07 * SS)), joint="curve")
    d.arc(sc(x - w * 0.32, y - s * 0.86, x + w * 0.1, y - s * 0.3), 200, 260, fill=(255, 255, 255, 220), width=max(1, int(s * 0.06 * SS)))
    d.rounded_rectangle(sc(x - w * 0.56, y + s * 0.15, x + w * 0.56, y + s * 0.33), radius=int(s * 0.06 * SS), fill=INK + (255,))


# ------------------------------------------------------------------------------------------------ the pages
class Ctx:
    def __init__(self, index, params, defs):
        self.index, self.params, self.defs = index, params, defs
        self.children, self.prev = [], []

    def bind(self, p):
        return [("Data", "Parameter %d" % self.index[p])]


def place_knob(ctx, d, p, cx, cy, size, ring=None, overlay="knob overlay"):
    strip, full = knob_strip(size, ring)
    rect = (cx - full / 2, cy - full / 2, full, full)
    cname = "knob_%d%s" % (size, "_ring" if ring else "")
    if cname not in ctx.defs:
        ctx.defs[cname] = component([focus_ring(full, full), film("knob", strip, FRAMES, (0, 0, full, full))], overlay)
    ctx.children.append(entry(p, cname, obj(("version", 1), ("handleName", "Data")), rect, remap=ctx.bind(p), focus="Yes"))
    ctx.prev.append(("strip", p, rect, strip, FRAMES))


def place_toggle(ctx, p, on, off, rect, k=1, n=1, prev_on=None):
    cname = "btn_%s_%s_%d_%d_%d_%d" % (on[:-4], off[:-4], k, n, round(rect[2]), round(rect[3]))
    if cname not in ctx.defs:
        ctx.defs[cname] = component([button("button", on, off, k, n, (0, 0, rect[2], rect[3]))], qlink=False)
    ctx.children.append(entry("%s %d" % (p, k), cname, obj(("version", 1), ("handleName", "Data")), rect, remap=ctx.bind(p)))
    ctx.prev.append(("button", p, rect, on, off, k, n))


def leds(cache, r, colour, tag):
    """(on, off) images of a light of radius r and a colour"""
    on, off = "led_%s_%d_on.png" % (tag, r), "led_%s_%d_off.png" % (tag, r)
    if on not in cache:
        cache[on] = led_image(os.path.join(OUT, on), r, colour, True)
        led_image(os.path.join(OUT, off), r, colour, False)
    return on, off, cache[on]


def draw_panel(ctx, img, shift):
    """the pedal; shift: the knobs are their second functions"""
    d = ImageDraw.Draw(img)
    enclosure(img)
    d = ImageDraw.Draw(img)
    cache = {}
    params = ctx.params
    # ---- the knobs
    for (p, p2, col, row, name, name2) in KNOBS:
        cx, cy = KX[col], KY[row]
        target = p2 if (shift and p2) else p
        if p == "Time":
            ring = 60
            labels = ["1/4", "1/2", "TAP", "2X", "4X", "8X"] if not shift else ["1/4X", "1/2X", "1X", "2X", "4X"]
            n = len(labels)
            for k, t in enumerate(labels):
                x, y = on_circle(cx, cy, ring + 18, (k + 0.5) / n)
                text(d, x, y, t, 11.5, INK, "bold")
            text(d, cx, cy + 84, "TIME" if not shift else "LOOP SPEED", 17, INK)
            place_knob(ctx, d, target, cx, cy, KNOB, ring=ring)
            continue
        ticks(d, cx, cy, KNOB / 2 + 5, KNOB / 2 + 11, 11, (150, 156, 170), 1.4)
        if target == "Shape":
            for k in range(4):
                x, y = on_circle(cx, cy, KNOB / 2 + 21, k / 3)
                shape_icon(d, k, x, y, 10)
        if target == "Reverb Time":
            for k, t in enumerate("ABCD"):
                x, y = on_circle(cx, cy, KNOB / 2 + 20, k / 3)
                text(d, x, y, t, 12, INK, "black")
        primary_col = INK if not shift or not p2 else (170, 176, 188)
        second_col = GREY if not shift else INK
        text(d, cx, cy + 66, name, 17, primary_col)
        if name2:
            text(d, cx, cy + 85, name2, 12.5, second_col, "bold")
        place_knob(ctx, d, target, cx, cy, KNOB)
    # ---- SELECT / SHIFT, SUBDIV and TEMPO
    bx, by = 118, 396
    on, off, size = leds(cache, 13, AMBER, "amber")
    # the key itself: always lit (it is SELECT when tapped); a tap flips TIME's mode
    place_toggle(ctx, "Time Mode", on, on, (bx - size / 2, by - size / 2, size, size))
    text(d, bx + 26, by - 8, "SELECT", 11, GREY, "bold", anchor="lm")
    d.ellipse(sc(bx + 17, by - 12, bx + 23, by - 4), outline=GREY + (255,), width=int(1.2 * SS))
    text(d, bx + 26, by + 8, "SHIFT", 11, INK if shift else GREY, "bold", anchor="lm")
    d.ellipse(sc(bx + 17, by + 4, bx + 23, by + 12), fill=(INK if shift else GREY) + (255,))
    d.line(sc(bx, by + 16, bx, by + 30), fill=LINE + (255,), width=int(2 * SS))
    d.line(sc(bx - 30, by + 30, bx + 30, by + 30), fill=LINE + (255,), width=int(2 * SS))
    d.line(sc(bx - 30, by + 30, bx - 30, by + 40), fill=LINE + (255,), width=int(2 * SS))
    d.line(sc(bx + 30, by + 30, bx + 30, by + 40), fill=LINE + (255,), width=int(2 * SS))
    for k, (x, colour, tag, t) in enumerate(((bx - 30, (255, 210, 50), "yellow", "SUBDIV"), (bx + 30, PURPLE, "purple", "TEMPO"))):
        on, off, size = leds(cache, 10, colour, tag)
        place_toggle(ctx, "Time Mode", on, off, (x - size / 2, by + 52 - size / 2, size, size), k=k, n=2)
        text(d, x, by + 76, t, 11, INK, "bold")
    # ---- the preset selector
    for (title, (x0, y0, x1, y1), effects, side) in FAMILIES:
        d.rounded_rectangle(sc(x0, y0, x1, y1), radius=int(9 * SS), outline=LINE + (255,), width=int(2 * SS))
        tw = d.textlength(title, font=font("black", 14)) / SS
        tx = x0 + 18 if side == "left" else x1 - 18 - tw
        d.rectangle(sc(tx - 6, y0 - 4, tx + tw + 6, y0 + 4), fill=body_col(y0) + (255,))
        text(d, tx, y0, title, 14, INK, "black", anchor="lm")
        for j, (k, name) in enumerate(effects):
            yy = y0 + 31 + 29 * j
            on, off, size = leds(cache, 9, AMBER, "amber9")
            lx = x0 + 22 if side == "left" else x1 - 22
            place_toggle(ctx, "Effect", on, off, (lx - size / 2, yy - size / 2, size, size), k=k, n=11)
            if side == "left":
                text(d, lx + 18, yy, name, 13, INK, "black", anchor="lm")
            else:
                text(d, lx - 18, yy, name, 13, INK, "black", anchor="rm")
    sx, sy = SEL
    text(d, sx, sy - 82, "FWD/REV", 11, GREY, "bold")
    on, off, size = leds(cache, 6, BLUE, "blue6")
    ring_off = "led_ring_6.png"
    if not os.path.exists(os.path.join(OUT, ring_off)):
        led_image(os.path.join(OUT, ring_off), 6, BLUE, False, ring=True)
    place_toggle(ctx, "Fwd/Rev", on, ring_off, (sx - size / 2, sy - 66 - size / 2, size, size))
    ticks(d, sx, sy, SEL_KNOB / 2 + 5, SEL_KNOB / 2 + 9, 44, (170, 176, 188), 1.2)
    place_knob(ctx, d, "Selector", sx, sy, SEL_KNOB)
    d.ellipse(sc(sx - 3, sy + 64, sx + 3, sy + 70), fill=GREY + (255,))
    text(d, sx, sy + 84, "SAVE", 11, GREY, "bold")
    d.line(sc(sx, sy + 96, sx, sy + 106), fill=GREY + (255,), width=SS)
    d.line(sc(sx, sy + 106, 1000, sy + 106), fill=GREY + (255,), width=SS)
    ux0, uy0 = 1004, 286
    d.rounded_rectangle(sc(ux0, uy0 + 8, ux0 + 134, uy0 + 30), radius=int(11 * SS), fill=(120, 180, 225, 255))
    text(d, ux0 + 67, uy0 + 19, "USER", 13, (255, 255, 255), "black")
    on, off, size = leds(cache, 8, (220, 60, 160), "pink8")
    img.alpha_composite(Image.open(os.path.join(OUT, off)).resize((size * SS, size * SS)), sc(1158 - size / 2, uy0 + 19 - size / 2))
    # ---- the variation lights, the wordmark under them
    (lon, loff), pad = light_images(LIGHT_W, LIGHT_H)
    for k, x in enumerate(LIGHTS_X):
        place_toggle(ctx, "Variation", lon, loff, (x - LIGHT_W / 2 - pad, LIGHTS_Y - LIGHT_H / 2 - pad, LIGHT_W + 2 * pad, LIGHT_H + 2 * pad), k=k, n=4)
        text(d, x, LIGHTS_Y - LIGHT_H / 2 - 20, "ABCD"[k], 11, GREY, "bold")
    text(d, 640, LIGHTS_Y + LIGHT_H / 2 + 24, "TERRARIUM", 15, INK, "black", spacing=0.12)
    # ---- the phrase looper
    pts = [sc(*p) for p in LOOPER_BOX]
    d.line(pts + [pts[0]], fill=LINE + (255,), width=int(2 * SS), joint="curve")
    title = "PHRASE LOOPER"
    tw = d.textlength(title, font=font("black", 14)) / SS
    d.rectangle(sc(974 - tw / 2 - 8, 340, 974 + tw / 2 + 8, 348), fill=body_col(344) + (255,))
    text(d, 974, 344, title, 14, INK, "black")
    for (p, x, y, side, caption) in (("Pre-FX", 800, 376, "left", "PRE-FX"), ("Looper Only", 800, 410, "left", "LOOPER ONLY"),
                                     ("Burst", 1148, 376, "right", "BURST"), ("Quantize", 1148, 410, "right", "QUANTIZE")):
        on, off, size = leds(cache, 9, (220, 60, 160), "pink9")
        place_toggle(ctx, p, on, off, (x - size / 2, y - size / 2, size, size))
        if side == "left":
            text(d, x + 18, y, caption, 12.5, INK, "black", anchor="lm")
        else:
            text(d, x - 18, y, caption, 12.5, INK, "black", anchor="rm")
    lx, ly = 974, 392
    for st, colour in ((1, (235, 50, 40)), (2, (60, 200, 90)), (3, (250, 210, 40)), (4, (200, 205, 215))):
        hn = "halo_%d.png" % st
        hs = halo_image(hn, 24, colour)
        ctx.children.append(image("loop state %d" % st, hn, (lx - hs / 2, ly - hs / 2, hs, hs),
                                  cond="IndexedEnabling/%d/5/Parameter %d" % (st, ctx.index["Loop State"])))
    on, off, size = leds(cache, 17, AMBER, "amber17")
    place_toggle(ctx, "Looper", on, off, (lx - size / 2, ly - size / 2, size, size))
    rx, ry = 950, 444
    d.rounded_rectangle(sc(rx + 8, ry - 11, rx + 150, ry + 11), radius=int(11 * SS), fill=(70, 160, 230, 255))
    text(d, rx + 84, ry, "REVERSE", 12.5, (255, 255, 255), "black")
    won, woff, wsize = leds(cache, 12, (235, 240, 250), "white12")
    place_toggle(ctx, "Loop Reverse", won, woff, (rx - wsize / 2, ry - wsize / 2, wsize, wsize))
    # ---- the footswitches on their line
    for (a, b) in ((SWITCH_X[0], 240), (540, SWITCH_X[2])):
        d.line(sc(a, SWITCH_Y, b, SWITCH_Y), fill=(150, 156, 170, 255), width=int(4 * SS))
    fs = 74
    up, down = footswitch_images(fs)
    for x in SWITCH_X:
        d.ellipse(sc(x - fs / 2 - 6, SWITCH_Y - fs / 2 - 6, x + fs / 2 + 6, SWITCH_Y + fs / 2 + 6), fill=body_col(SWITCH_Y) + (255,))
    place_toggle(ctx, "Tap/Rec", down, up, (SWITCH_X[0] - fs / 2, SWITCH_Y - fs / 2, fs, fs))
    place_toggle(ctx, "Bypass", up, up, (SWITCH_X[1] - fs / 2, SWITCH_Y - fs / 2, fs, fs))
    place_toggle(ctx, "Hold/Stop", down, up, (SWITCH_X[2] - fs / 2, SWITCH_Y - fs / 2, fs, fs))
    text(d, SWITCH_X[0] - 12, SWITCH_Y - 66, "TAP", 15, INK, "black", anchor="lm")
    text(d, SWITCH_X[0] - 12, SWITCH_Y - 49, "REC/PLAY/DUB", 11.5, GREY, "bold", anchor="lm")
    text(d, SWITCH_X[2] + 12, SWITCH_Y - 66, "HOLD", 15, INK, "black", anchor="rm")
    text(d, SWITCH_X[2] + 12, SWITCH_Y - 49, "STOP", 11.5, GREY, "bold", anchor="rm")
    # the effect's light over the middle switch (lit while it is on) and HOLD's light
    on, off, size = leds(cache, 7, (235, 50, 40), "red7")
    img.alpha_composite(Image.open(os.path.join(OUT, off)).resize((size * SS, size * SS)), sc(SWITCH_X[1] - size / 2, SWITCH_Y - 62 - size / 2))
    ctx.children.append(image("engaged", on, (SWITCH_X[1] - size / 2, SWITCH_Y - 62 - size / 2, size, size),
                              cond="IndexedEnabling/0/2/Parameter %d" % ctx.index["Bypass"]))
    on, off, size = leds(cache, 7, AMBER, "amber7")
    hx, hy = SWITCH_X[2] - 70, SWITCH_Y - 66
    img.alpha_composite(Image.open(os.path.join(OUT, off)).resize((size * SS, size * SS)), sc(hx - size / 2, hy - size / 2))
    ctx.children.append(image("held", on, (hx - size / 2, hy - size / 2, size, size),
                              cond="IndexedEnabling/1/2/Parameter %d" % ctx.index["Hold"]))
    # the emblem and the name between the first two switches
    lx0 = 236
    dome(d, lx0 + 30, SWITCH_Y + 6, 34)
    text(d, lx0 + 70, SWITCH_Y + 2, "TERRARIUM", 30, INK, "black", anchor="lm", spacing=0.02)
    if shift:
        text(d, 340, 18 + 2, "SHIFT: SECOND FUNCTIONS", 11, GREY, "bold")


def draw_looper(ctx, img):
    """F2 LOOPER: the keys, the switches, the knobs, the state"""
    enclosure(img)
    d = ImageDraw.Draw(img)
    text(d, 40, 48, "PHRASE LOOPER", 30, INK, "black", anchor="lm")
    text(d, 42, 80, "Up to 60 s, overdubs, undo. The left footswitch does REC/PLAY/DUB and the right one STOP while LOOPER is on.",
         13, GREY, "bold", anchor="lm")
    # the state, large
    d.rounded_rectangle(sc(860, 24, 1240, 92), radius=int(12 * SS), fill=(30, 34, 46, 255))
    rect = (872, 30, 356, 56)
    ctx.defs["state_display"] = component([label("Value", (0, 0, rect[2], rect[3]), 34, "ffffc040", "centred", style="Bold")], qlink=False)
    ctx.children.append(entry("loop state", "state_display", obj(("version", 1), ("handleName", "Data")), rect,
                              remap=ctx.bind("Loop State"), invalid="Hide"))
    ctx.prev.append(("display", "Loop State", rect))
    # the keys
    keys = [("Rec/Play/Dub", "REC / PLAY\n/ DUB", (190, 40, 36)), ("Stop", "STOP", (60, 66, 84)),
            ("Undo", "UNDO\nOVERDUB", (60, 66, 84)), ("Erase", "ERASE", (60, 66, 84))]
    kw, kh = 210, 110
    for i, (p, cap, colour) in enumerate(keys):
        x, y = 40 + i * (kw + 18), 120
        on, off = "key_%s_on.png" % p.replace("/", "_").lower(), "key_%s_off.png" % p.replace("/", "_").lower()
        key_image(on, kw, kh, cap, True, colour)
        key_image(off, kw, kh, cap, False, colour)
        place_toggle(ctx, p, on, off, (x, y, kw, kh))
    # the switches
    cache = {}
    toggles = [("Looper", "LOOPER ON", AMBER), ("Pre-FX", "PRE-FX", (220, 60, 160)), ("Looper Only", "LOOPER ONLY", (220, 60, 160)),
               ("Burst", "BURST", (220, 60, 160)), ("Quantize", "QUANTIZE", (220, 60, 160)), ("Loop Reverse", "REVERSE", BLUE)]
    for i, (p, cap, colour) in enumerate(toggles):
        x, y = 70 + i * 196, 300
        on, off, size = leds(cache, 16, colour, "big%d" % i)
        place_toggle(ctx, p, on, off, (x - size / 2, y - size / 2, size, size))
        text(d, x, y + 34, cap, 14, INK, "black")
    hints = ["on: the footswitches", "the loop through", "the effects muted", "record while held:", "loops to whole beats", "plays backwards"]
    hints2 = ["loop", "the effects", "(reverb, filter stay)", "press, release, again", "of the tempo", ""]
    for i, (h1, h2) in enumerate(zip(hints, hints2)):
        x = 70 + i * 196
        text(d, x, 356, h1, 11.5, GREY, "bold")
        text(d, x, 372, h2, 11.5, GREY, "bold")
    # the knobs
    for i, (p, name) in enumerate((("Loop Level", "LOOP LEVEL"), ("Fade Time", "FADE TIME"), ("Loop Speed", "SPEED"), ("Mix", "MIX"))):
        cx, cy = 190 + i * 300, 488
        ticks(d, cx, cy, KNOB / 2 + 5, KNOB / 2 + 11, 11, (150, 156, 170), 1.4)
        text(d, cx, cy + 62, name, 17, INK)
        place_knob(ctx, d, p, cx, cy, KNOB)
        vrect = (cx - 80, cy + 76, 160, 24)
        cname = "value_text"
        if cname not in ctx.defs:
            ctx.defs[cname] = component([label("Value", (0, 0, 160, 24), 17, argb(GREY), "centred", style="Bold")], qlink=False)
        ctx.children.append(entry(p + " value", cname, obj(("version", 1), ("handleName", "Data")), vrect, remap=ctx.bind(p)))
        ctx.prev.append(("value", p, vrect))


def draw_setup(ctx, img):
    """F3 SETUP: the pedal's global configuration that the MPC can use"""
    enclosure(img)
    d = ImageDraw.Draw(img)
    text(d, 40, 48, "SETUP", 30, INK, "black", anchor="lm")
    groups = [("Bypass Style", "BYPASS", ["NO TRAILS", "TRAILS"], ["the effect stops", "its tail rings on"]),
              ("Loop Shape", "LOOPER FADES", ["IN AND OUT", "IN ONLY", "OUT ONLY"], ["FADE TIME at play", "and at stop", ""]),
              ("Loop Order", "LOOPER ORDER", ["REC > PLAY > DUB", "REC > DUB > PLAY"], ["", ""])]
    cache = {}
    for g, (p, title, choices, notes) in enumerate(groups):
        x0 = 40 + g * 410
        d.rounded_rectangle(sc(x0, 100, x0 + 380, 330), radius=int(10 * SS), outline=LINE + (255,), width=int(2 * SS))
        tw = d.textlength(title, font=font("black", 15)) / SS
        d.rectangle(sc(x0 + 14, 96, x0 + 26 + tw, 104), fill=body_col(100) + (255,))
        text(d, x0 + 20, 100, title, 15, INK, "black", anchor="lm")
        n = len(choices)
        for k, cap in enumerate(choices):
            y = 146 + k * 56
            on, off, size = leds(cache, 12, AMBER, "set%d" % g)
            place_toggle(ctx, p, on, off, (x0 + 34 - size / 2, y - size / 2, size, size), k=k, n=n)
            text(d, x0 + 58, y, cap, 16, INK, "black", anchor="lm")
    lines = [
        "The pedal's footswitches are the keys at the bottom of the PANEL page: TAP (or REC/PLAY/DUB), BYPASS, HOLD (or STOP).",
        "TIME follows the MPC's tempo in SUBDIV mode; TAP, or SELECT, sets a tempo of Terrarium's own (TEMPO mode).",
        "The selector turns through the 44 effects and variations; the MPC's presets are the same 44 with their knobs set.",
        "SHIFT: press F1 again. The second functions are on that page, under the same Q-Links.",
    ]
    for i, ln in enumerate(lines):
        text(d, 44, 390 + i * 30, ln, 14, GREY, "bold", anchor="lm")
    dome(d, 1180, 590, 30)


# ------------------------------------------------------------------------------------------------ main
def main():
    pil()
    params_path = os.path.join(ROOT, "build", "params.json")
    if not os.path.isfile(params_path):
        raise SystemExit("build/params.json is missing: run the SDK's tools/build.py . --target native first")
    info = json.load(open(params_path))
    params = {p["name"]: p for p in info["params"]}
    index = {n: p["index"] for n, p in params.items()}

    os.makedirs(OUT, exist_ok=True)
    os.makedirs(PREVIEW, exist_ok=True)
    for d_ in (OUT, PREVIEW):
        for f in os.listdir(d_):
            if f.endswith((".png", ".json")):
                os.remove(os.path.join(d_, f))

    defs = {"knob overlay": knob_overlay("Unipolar")}
    tabs, qmaps, previews = [], [], []
    top = [r for r in ((KX[0] - 60, KY[0] - 60, KX[3] - KX[0] + 120, 160),)]
    bottom = (KX[0] - 80, KY[1] - 80, KX[3] - KX[0] + 140, 190)
    sel_rect = (680, 50, 500, 270)
    pages = [
        ("PANEL", 0, 0, lambda c, im: draw_panel(c, im, False),
         [(top[0], ["Activity", "Shape", "Filter", "Mix"]), (bottom, ["Time", "Repeats", "Space", "Loop Level"]),
          (sel_rect, ["Selector", "Variation", "Effect", "Fwd/Rev"])]),
        ("SHIFT", 0, 1, lambda c, im: draw_panel(c, im, True),
         [(top[0], ["Activity", "Mod Freq", "Resonance", "Effect Volume"]), (bottom, ["Loop Speed", "Mod Depth", "Reverb Time", "Fade Time"]),
          (sel_rect, ["Selector", "Variation", "Effect", "Fwd/Rev"])]),
        ("LOOPER", 1, 0, draw_looper, [((40, 420, 1200, 200), ["Loop Level", "Fade Time", "Loop Speed", "Mix"])]),
        ("SETUP", 2, 0, draw_setup, [((40, 96, 1200, 240), ["Bypass Style", "Loop Shape", "Loop Order", None])]),
    ]
    for (name, fn, sub, draw, banks) in pages:
        img = Image.new("RGBA", (W * SS, H * SS), BACK + (255,))
        ctx = Ctx(index, params, defs)
        draw(ctx, img)
        bg_name = "page_%s.png" % name.lower()
        img.resize((W, H), Image.LANCZOS).convert("RGB").save(os.path.join(OUT, bg_name), optimize=True)
        root = obj(("version", 2), ("actions", []),
                   ("backgroundData", obj(("version", 1), ("focussed", obj(("version", 1), ("colour", argb(BACK)), ("image", ""))),
                                          ("unfocussed", obj(("version", 1), ("colour", argb(BACK)), ("image", ""))))),
                   ("ignoreMousePresses", False), ("disableCoarseDataWheel", False),
                   ("componentsData", [image("panel", bg_name, (0, 0, W, H))] + ctx.children))
        tabs.append(obj(("version", 1), ("tabName", name), ("fnKeyIndex", fn), ("fnKeySubIndex", sub),
                        ("componentDefinition", root),
                        ("qlinkBoundsData", ["%d %d %d %d" % tuple(round(v) for v in r) for r, _ in banks])))
        ql = {}
        for b, (_, names) in enumerate(banks):
            for c, n in enumerate(names):
                ql[13 + c - 4 * b] = index[n] if n else -1
        qmaps.append(obj(("Tab", fn + 1), ("SubTab", sub + 1), ("Bank Direction", "RowTopDown"),
                         ("Q-Links", O([("Q-Link %d" % q, ql.get(q, -1)) for q in range(1, 17)]))))
        previews.append((bg_name, ctx.prev + [("cond",) + c for c in PREV_COND]))
        PREV_COND.clear()

    tui = obj(("pageData", obj(
        ("version", 1),
        ("componentDefinitions", obj(("version", 2), ("importFiles", []),
                                     ("localComponentDefinitions", [obj(("key", k), ("value", v)) for k, v in defs.items()]))),
        ("replacementStrings", []),
        ("info", obj(("version", 1), ("type", "CompleteDescription"))),
        ("tabs", tabs))))
    open(os.path.join(OUT, "TUI.json"), "w").write(dumps(tui) + "\n")
    program_qlinks = ["Activity", "Shape", "Filter", "Mix", "Time", "Repeats", "Space", "Loop Level",
                      "Selector", "Mod Freq", "Resonance", "Effect Volume", "Variation", "Mod Depth", "Reverb Time", "Fade Time"]
    qfile = obj(("version", 4), ("info", obj(("version", 1), ("type", "CompleteDescription"))),
                ("Screen Mode Q-Links", obj(("version", 4), ("map", qmaps))),
                ("Program Mode Q-Links", O([("Q-Link %d" % (i + 1), index[n]) for i, n in enumerate(program_qlinks)])))
    open(os.path.join(OUT, "Q-Links.json"), "w").write(dumps(qfile) + "\n")
    make_previews(previews, params)
    n_png = len([f for f in os.listdir(OUT) if f.endswith(".png")])
    big = max(Image.open(os.path.join(OUT, f)).size[1] for f in os.listdir(OUT) if f.endswith(".png"))
    print("skins/: %d pages, %d components, %d images (tallest %d px); previews in preview/" % (len(tabs), len(defs), n_png, big))


def make_previews(previews, params):
    for n, (bg_name, items) in enumerate(previews):
        img = Image.open(os.path.join(OUT, bg_name)).convert("RGBA")
        d = ImageDraw.Draw(img)
        for it in items:
            if it[0] == "cond":
                kind, p, rect = "cond", None, it[2]
            else:
                kind, p, rect = it[0], it[1], it[2]
            x, y, w, h = [int(round(v)) for v in rect]
            v = params[p]["default"] if p in params else 0
            if kind == "strip":
                s = Image.open(os.path.join(OUT, it[3]))
                fr = it[4]
                fh = s.size[1] // fr
                f = int(round(v * (fr - 1)))
                img.alpha_composite(s.crop((0, f * fh, s.size[0], f * fh + fh)), (x, y))
            elif kind == "button":
                on, off, k, nn = it[3], it[4], it[5], it[6]
                cur = int(round(v * (nn - 1))) if nn > 1 else int(round(v))
                lit = (cur == k) if nn > 1 else (cur == 1)
                im = Image.open(os.path.join(OUT, on if lit else off)).convert("RGBA")
                img.alpha_composite(im.resize((w, h)), (x, y))
            elif kind == "cond":
                _, file, rect_, cond = it
                k, nn, pidx = cond.split("/")[1], cond.split("/")[2], int(cond.split(" ")[-1])
                pname = [q for q in params if params[q]["index"] == pidx][0]
                if int(round(params[pname]["default"] * (int(nn) - 1))) == int(k):
                    xx, yy, ww, hh = [int(round(v)) for v in rect_]
                    img.alpha_composite(Image.open(os.path.join(OUT, file)).convert("RGBA").resize((ww, hh)), (xx, yy))
            elif kind == "display":
                d.text((x + w / 2, y + h / 2), params[p]["display"].upper(), font=ImageFont.truetype(font_path("bold"), 30), fill=(255, 192, 64), anchor="mm")
            elif kind == "value":
                d.text((x + w / 2, y + h / 2), params[p]["display"], font=ImageFont.truetype(font_path("bold"), 16), fill=GREY, anchor="mm")
        img.convert("RGB").save(os.path.join(PREVIEW, "%02d_%s" % (n + 1, bg_name[5:])))


if __name__ == "__main__":
    main()
