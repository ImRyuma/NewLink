# Writes stream/headset/src/battery_strips.h: where the battery lights go on each controller model of the headset app, low
# on the handle, facing the user, where a PICO 4 controller has its own. Also gives the driver's PICO models a "status"
# part there, on which SteamVR's dashboard draws the battery (Valve's models have one). Run after the models change, that
# is after convert_webxr_controllers.py (needs numpy):
#   python stream/tools/make_battery_strips.py
# Each strip is laid on the handle by casting rays at the meshes (assets/controllers/*.bin, see headset_mesh in
# convert_webxr_controllers.py), in the OpenXR grip pose's frame.
import json
import math
import os

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.join(HERE, "../headset/assets/controllers")
OUT = os.path.join(HERE, "../headset/src/battery_strips.h")
MODELS = os.path.join(HERE, "../driver/resources/rendermodels")
PROFILES = ("pico-4", "pico-4u", "oculus-touch-v2", "oculus-touch-v3", "meta-quest-touch-plus", "meta-quest-touch-pro",
            "htc-vive-focus-3")
WIDTH, HEIGHT, COLUMNS = 0.0126, 0.0042, 9   # metres; points across
ABOVE = 0.0004         # over the surface
# SteamVR's picture for a status part (dashboard/css, controllerstatus): 256 x 256 px, a hand icon and, under it, four
# lights. Only the lights are taken: left, top, right, bottom. They are elsewhere under 15 %, which PICO never gives.
STATUS_LIGHTS = (62, 172, 199, 197)
STATUS_WIDTH = 0.0142  # metres
FROM_BOTTOM = 0.016    # up the handle


def load(name):
    with open(os.path.join(ASSETS, name + ".bin"), "rb") as f:
        b = f.read()
    n, m = np.frombuffer(b, "<u4", 2)
    v = np.frombuffer(b, np.dtype([("p", "<i2", 3), ("rest", "V14")]), n, 8)
    return v["p"] * 1e-4, np.frombuffer(b, "<u2", m, 8 + 20 * int(n)).reshape(-1, 3)


def hit(points, tris, origin, d):
    """The first point of the mesh along a ray, or None."""
    a = points[tris[:, 0]]
    e1, e2 = points[tris[:, 1]] - a, points[tris[:, 2]] - a
    h = np.cross(d, e2)
    det = (e1 * h).sum(1)
    ok = abs(det) > 1e-14
    f = 1 / np.where(ok, det, 1)
    s = origin - a
    q = np.cross(s, e1)
    u, v, t = f * (s * h).sum(1), f * (q @ d), f * (e2 * q).sum(1)
    ok &= (u >= -1e-6) & (v >= -1e-6) & (u + v <= 1 + 1e-6) & (t > 0)
    return origin + d * t[ok].min() if ok.any() else None


def turn(axis, degrees):
    c, s = math.cos(math.radians(degrees)), math.sin(math.radians(degrees))
    return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]]) if axis == "y" else np.array([[1, 0, 0], [0, c, -s], [0, s, c]])


def frame(out, up):
    out = out / np.linalg.norm(out)
    right = np.cross(up, out)
    right /= np.linalg.norm(right)
    return np.stack([right, np.cross(out, right), out], 1)


def strip(profile, side):
    points, tris = load("%s_%s" % (profile, side))
    m = 1 if side == "left" else -1
    # The PICO 4 model's own battery part: its middle and facing in the frame of the driver's poses, taken to the grip's
    # (GripToTouchPose in stream/driver/server.cpp).
    q = turn("y", 6 * m) @ turn("x", -6)
    facing, up = q @ np.array([0, 0.944, 0.33]), q @ np.array([0, 0.33, -0.944])
    if profile == "pico-4":
        r = frame(facing, up)
        middle = q @ np.array([0.0066 * m, 0.007, 0.1457]) + np.array([-0.01 * m, -0.035, 0]) + q @ np.array([0, 0, -0.11])
    else:
        z = points[:, 2].max() - FROM_BOTTOM
        near = points[abs(points[:, 2] - z) < 0.004]
        middle, out = np.array([(near[:, 0].min() + near[:, 0].max()) / 2, near[:, 1].mean(), z]), facing
        for _ in range(4):   # settle on the surface and its slope
            r = frame(out, up)
            found = np.array([hit(points, tris, middle + r @ np.array([a * WIDTH / 2, b * HEIGHT / 2, 0.12]), -r[:, 2])
                              for a in (-1, 0, 1) for b in (-1, 0, 1)])
            middle = found.mean(0)
            out = np.linalg.svd(found - middle)[2][2]
            out = out if out @ facing > 0 else -out
        r = frame(out, up)
    rows = []
    for a in np.linspace(-0.5, 0.5, COLUMNS):
        for b in (-0.5, 0.5):
            p = hit(points, tris, middle + r @ np.array([a * WIDTH, b * HEIGHT, 0.02]), -r[:, 2])
            assert p is not None, "%s %s: off the handle" % (profile, side)
            rows.append(p + r[:, 2] * ABOVE)
    return np.round(np.array(rows) * 1e5).astype(int)


def status(name, side):
    """<name>_status.obj: the handle's surface at the lights' place, in the driver's frame, showing only the four lights of
    SteamVR's picture."""
    folder = os.path.join(MODELS, name)
    points, tris = [], []
    for part in ("body", "body1"):
        first = len(points)
        for line in open(os.path.join(folder, "%s_%s.obj" % (name, part))):
            w = line.split()
            if w and w[0] == "v":
                points.append([float(x) for x in w[1:4]])
            elif w and w[0] == "f":
                tris.append([first + int(c.split("/")[0]) - 1 for c in w[1:4]])
    points, tris = np.array(points), np.array(tris)
    m = 1 if side == "left" else -1
    r = frame(np.array([0, 0.944, 0.33]), np.array([0, 0.33, -0.944]))
    if "ultra" in name:
        z = points[:, 2].max() - FROM_BOTTOM
        near = points[abs(points[:, 2] - z) < 0.004]
        middle = np.array([(near[:, 0].min() + near[:, 0].max()) / 2, near[:, 1].max(), z])
    else:
        middle = np.array([0.0066 * m, 0.007, 0.1457])
    left, top, right, bottom = STATUS_LIGHTS
    width = STATUS_WIDTH
    height = width * (bottom - top) / (right - left)
    rows, lines, faces = 3, [], []
    for j in range(rows):
        for i in range(COLUMNS):
            u, v = i / (COLUMNS - 1), j / (rows - 1)
            p = hit(points, tris, middle + r @ np.array([(u - 0.5) * width, (v - 0.5) * height, 0.03]), -r[:, 2])
            assert p is not None, "%s: status off the handle" % name
            lines.append(("v %.5f %.5f %.5f" % tuple(p + r[:, 2] * ABOVE),
                          "vt %.4f %.4f" % ((left + u * (right - left)) / 256, 1 - (bottom + v * (top - bottom)) / 256)))
    for j in range(rows - 1):
        for i in range(COLUMNS - 1):
            a = j * COLUMNS + i + 1
            faces += [(a, a + 1, a + COLUMNS + 1), (a, a + COLUMNS + 1, a + COLUMNS)]
    with open(os.path.join(folder, name + "_status.obj"), "w", newline="\n") as f:
        f.write("mtllib %s_body.mtl\n" % name + "\n".join(v for v, _ in lines) + "\n" + "\n".join(t for _, t in lines) +
                "\nvn %.4f %.4f %.4f\nusemtl body\n" % tuple(r[:, 2]) +
                "\n".join("f " + " ".join("%d/%d/1" % (k, k) for k in f3) for f3 in faces) + "\n")
    path = os.path.join(folder, name + ".json")
    with open(path, encoding="utf-8") as f:
        model = json.load(f)
    model["components"]["status"] = {"filename": name + "_status.obj", "visibility": {"default": False}}
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(model, f, indent=2)
        f.write("\n")


for side in ("left", "right"):
    for model in ("newlink_pico4_controller_", "newlink_pico4ultra_controller_"):
        status(model + side, side)

with open(OUT, "w", newline="\r\n") as f:
    f.write("// Written by stream/tools/make_battery_strips.py: do not edit. The battery lights' place on each controller model, a\n"
            "// triangle strip from the first light to the last (bottom, top, bottom...), grip frame, in hundredths of a millimetre.\n"
            "#pragma once\n#include <cstdint>\n\n"
            "constexpr int kBatteryStripPoints = %d;\n"
            "struct BatteryStrip { const char* profile; int16_t side[2][kBatteryStripPoints][3]; };   // 0: left\n"
            "constexpr BatteryStrip kBatteryStrips[] = {\n" % (COLUMNS * 2))
    for profile in PROFILES:
        f.write('  {"%s", {' % profile)
        for side in ("left", "right"):
            f.write("\n    {" + ", ".join("{%d, %d, %d}" % tuple(p) for p in strip(profile, side)) + "}" + ("," if side == "left" else ""))
        f.write("}},\n")
    f.write("};\n")
