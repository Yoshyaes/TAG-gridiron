"""Contact sheets for the mocap catalog: one PNG per capture, stick figures from the source BVH (catalog.py's joint cache).

  py -3.12 -I Tools/Anim/catalog_sheet.py                       every capture in the review queue and every loaded one
  py -3.12 -I Tools/Anim/catalog_sheet.py --names A,B           just these captures (catalog names, no A_TAG_Pack_ / __P0n)
  py -3.12 -I Tools/Anim/catalog_sheet.py --category Blocking   a whole category (all of it)
        [--catalog Tools/Anim/catalog] [--out %LOCALAPPDATA%/TAGCatalog/sheets] [--jobs 4] [--skip-existing]

Writes %LOCALAPPDATA%\\TAGCatalog\\sheets\\<Category>\\<capture>.png (outside the repo: images of the licensed captures stay
on this machine). Run catalog.py first (the records and the joint cache).

A sheet: a title bar (capture, category, men, length, loaded / played, the auto title, the review reasons); then bands of
up to 8 columns, ~10 frames evenly spaced plus the key moments (marked in the column head with their time and what
happens, highlighted). Each band: a top row seen from above and a side row seen from P01's left (his first facing points
right in both; in the top view his left is up). Each cell is centred on the men at that frame at one scale for the whole
sheet; the grid is 1 yard (0.914 m). Each man has his own colour, his label (P01...) and measured role; his left limbs are
drawn lighter than his right; an arrow from his pelvis shows his body facing; a brown dot is a ball held at his chest.
The first cell of each band: the whole capture from above (pelvis paths, start dots, end arrows, the scale) and the
pelvis heights over time (0-1.2 m, the down line at 0.45 m) with the band's frames ticked.
"""
import argparse
import glob
import json
import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import catalog as C  # noqa: E402

LOCAL = os.environ.get("LOCALAPPDATA", os.path.expanduser("~"))
YD = 0.9144
COLS = [(220, 40, 40), (40, 90, 220), (20, 150, 60), (230, 130, 0), (140, 50, 190), (0, 150, 160), (140, 90, 40), (220, 80, 170),
        (90, 90, 90), (160, 160, 0), (0, 0, 120), (120, 0, 0)]
BONES = [("Hips", "Spine1"), ("Spine1", "Spine3"), ("Spine3", "Neck"), ("Neck", "Head"),
         ("Spine3", "LeftArm"), ("LeftArm", "LeftForeArm"), ("LeftForeArm", "LeftHand"),
         ("Spine3", "RightArm"), ("RightArm", "RightForeArm"), ("RightForeArm", "RightHand"),
         ("Hips", "LeftUpLeg"), ("LeftUpLeg", "LeftLeg"), ("LeftLeg", "LeftFoot"), ("LeftFoot", "LeftToeBase"),
         ("Hips", "RightUpLeg"), ("RightUpLeg", "RightLeg"), ("RightLeg", "RightFoot"), ("RightFoot", "RightToeBase")]
CELL = 230          # px, a cell's width (and the top view's height)
SIDE_H = 210        # px, the side view's height
HEAD_H = 34         # px, a column head
MAXCOL = 6
BG, GRID, GROUND, INK = (250, 250, 247), (222, 222, 215), (120, 110, 90), (30, 30, 30)


def font(sz, bold=False):
    for f in (("arialbd.ttf" if bold else "arial.ttf"), ("segoeuib.ttf" if bold else "segoeui.ttf"), "DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(f, sz)
        except OSError:
            continue
    return ImageFont.load_default()


def light(c, k=0.55):
    return tuple(int(v + (255 - v) * k) for v in c)


def pick_frames(n_frames, keys, want=10, maxcol=16):
    """(frame, label or None) - evenly spaced frames, the key moments merged in (a key replaces an even frame within 3)."""
    last = max(0, n_frames - 1)
    even = sorted(set(int(round(x)) for x in np.linspace(0, last, want)))
    out = {f: None for f in even}
    for t, what in keys:
        f = min(last, max(0, int(round(t * C.HZ))))
        near = [e for e in out if abs(e - f) <= 3 and out[e] is None]
        if near:
            del out[near[0]]
        if f in out and out[f]:
            out[f] = out[f] + "; " + what
        else:
            out[f] = what
    fr = sorted(out.items())
    if len(fr) > maxcol:
        keyed = [x for x in fr if x[1]]
        plain = [x for x in fr if not x[1]]
        keep = keyed[:maxcol]
        room = maxcol - len(keep)
        if room > 0:
            idx = np.linspace(0, len(plain) - 1, room).round().astype(int) if plain else []
            keep += [plain[i] for i in sorted(set(idx))]
        fr = sorted(keep)
    return fr


def render(job):
    cat, cap, rec, cache, bvh_root, side_dir, out_path = job
    try:
        return _render(cat, cap, rec, cache, bvh_root, side_dir, out_path)
    except Exception as e:
        return cap, "error: %s" % str(e)[:200]


def _render(cat, cap, rec, cache, bvh_root, side_dir, out_path):
    labels = sorted(rec["men"])
    men = []
    for lb in labels:
        r = rec["men"][lb]
        asset = r["asset"]
        sp = os.path.join(side_dir, cat, asset + ".json")
        j = json.load(open(sp))
        s = j["source"]
        D = C.load_man(asset, os.path.join(bvh_root, cat, s["src"] + ".bvh"), int(s["frames_out"]), cache)
        men.append((lb, r, C.Man(lb, asset, D, {}, two_hand=cat != "Blocking")))
    if not men:
        return cap, "no men"
    M0 = men[0][2]
    o = M0.pel[0, :2].copy()
    h0 = math.radians(M0.face[0])
    fx = np.array([math.cos(h0), math.sin(h0)])
    fy = np.array([-fx[1], fx[0]])

    def loc(P):  # (..., 3) -> capture frame (x fwd, y left, z)
        g = P[..., :2] - o
        return np.stack([g @ fx, g @ fy, P[..., 2]], axis=-1)
    L = {lb: loc(m.P) for lb, r, m in men}
    nmax = max(m.n for _, _, m in men)
    keys = [(k["t"], "%s %s" % (k["what"], ",".join(k["men"])) if len(men) > 1 or k["what"] in ("down", "up") else k["what"]) for k in rec.get("key_moments", []) if k.get("t") is not None]
    frames = pick_frames(nmax, keys)
    # the scale: the men's spread while they are together (within 3.5 m of each other; else the tightest frame), 2.6-6.5 m
    # across a cell; men farther off are cut at the cell's edge (the first cell shows the whole capture)
    sp_all, sp_x = [], []
    for f, _ in frames:
        pts = np.array([L[lb][min(f, m.n - 1), C.JI["Hips"], :2] for lb, _, m in men])
        if len(pts) > 1:
            sp_all.append(max(float(np.ptp(pts[:, 0])), float(np.ptp(pts[:, 1]))))
            sp_x.append(float(np.ptp(pts[:, 0])))
    close = [x for x in sp_all if x <= 3.5]
    spread = max(close) if close else (min(sp_all) if sp_all else 0.0)
    closex = [x for x, a in zip(sp_x, sp_all) if a <= 3.5]
    spread_x = max(closex) if closex else (min(sp_x) if sp_x else 0.0)
    win = min(6.5, max(2.6, spread + 1.6))
    ppm = CELL / win
    # (the side view: as large as the turf-to-head height allows, smaller only for men together but spread along P01's facing)
    nat = (SIDE_H - 30) / 2.15
    ppm_s = max(0.55 * nat, min(nat, CELL / (spread_x + 1.4)))
    nb = int(math.ceil(len(frames) / MAXCOL))
    per = int(math.ceil(len(frames) / nb))
    ncol = per + 1
    bands = [frames[i:i + per] for i in range(0, len(frames), per)]
    band_h = HEAD_H + CELL + SIDE_H + 8
    title_h = 96
    W, H = ncol * CELL, title_h + len(bands) * band_h + 6
    img = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(img)
    fT, fB, fS, fXS = font(20, True), font(15, True), font(13), font(11)
    # ---- the title bar
    d.rectangle([0, 0, W, title_h], fill=(36, 40, 52))
    played = rec.get("played", 0)
    d.text((10, 6), "%s" % cap, font=fT, fill=(255, 255, 255))
    info = "%s  |  %d man%s  |  %.2f s  |  %s  |  played %d" % (cat, len(men), "" if len(men) == 1 else "", rec.get("len") or 0, "LOADED" if rec.get("loaded") else "not loaded", played)
    d.text((10, 32), info, font=fS, fill=(200, 205, 215))
    d.text((10, 52), "auto: " + (rec.get("auto_title") or ""), font=fB, fill=(255, 225, 120))
    rv = rec.get("review") or []
    if rv:
        txt = "review (%s): " % (rec.get("priority") or "-") + "; ".join(rv)
        d.text((10, 74), txt[:int(W / 6.2)], font=fXS, fill=(255, 160, 150))
    # legend (right side of the title bar)
    lx = W - 10
    for i, (lb, r, m) in enumerate(reversed(men)):
        col = COLS[(len(men) - 1 - i) % len(COLS)]
        named = (r.get("named_role") or {}).get("role")
        s = "%s %s%s" % (lb, r.get("role"), " (named %s)" % named if named and named != r.get("role") else "")
        tw = d.textlength(s, font=fS)
        if lx - tw - 20 < W * 0.55:
            break
        d.rectangle([lx - tw - 18, 34, lx - tw - 6, 46], fill=col)
        d.text((lx - tw, 32), s, font=fS, fill=(235, 235, 235))
        lx -= tw + 30
    y0 = title_h
    for band in bands:
        draw_overview(d, men, L, band, nmax, 0, y0, fXS, fS)
        for ci, (f, what) in enumerate(band):
            # (each cell drawn on its own image: a man beyond its edge is cut there)
            sub = Image.new("RGB", (CELL, HEAD_H + CELL + SIDE_H), BG)
            draw_cell(ImageDraw.Draw(sub), men, L, f, what, 0, 0, ppm, ppm_s, fS, fXS)
            img.paste(sub, ((ci + 1) * CELL, y0))
        y0 += band_h
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    img.save(out_path, optimize=False, compress_level=6)
    return cap, "ok"


def draw_overview(d, men, L, band, nmax, x0, y0, fXS, fS):
    # head
    d.rectangle([x0, y0, x0 + CELL - 1, y0 + HEAD_H - 1], fill=(230, 230, 222))
    d.text((x0 + 6, y0 + 3), "whole capture, from above", font=fXS, fill=INK)
    d.text((x0 + 6, y0 + 17), "P01 faces right at the start", font=fXS, fill=(90, 90, 90))
    # paths
    top = y0 + HEAD_H
    pts = np.concatenate([L[lb][:, C.JI["Hips"], :2] for lb, _, _ in men], axis=0)
    lo, hi = pts.min(0), pts.max(0)
    span = max(3.0, float(max(hi - lo)) + 1.0)
    s = (CELL - 16) / span
    c = (lo + hi) / 2
    tx = lambda p: (x0 + CELL / 2 + (p[0] - c[0]) * s, top + CELL / 2 - (p[1] - c[1]) * s)
    # yard grid
    g0 = math.floor((c[0] - span / 2) / YD) * YD
    for k in range(int(span / YD) + 3):
        gx = g0 + k * YD
        X = x0 + CELL / 2 + (gx - c[0]) * s
        if x0 <= X <= x0 + CELL:
            d.line([X, top, X, top + CELL], fill=GRID)
    g1 = math.floor((c[1] - span / 2) / YD) * YD
    for k in range(int(span / YD) + 3):
        gy = g1 + k * YD
        Y = top + CELL / 2 - (gy - c[1]) * s
        if top <= Y <= top + CELL:
            d.line([x0, Y, x0 + CELL, Y], fill=GRID)
    for i, (lb, r, m) in enumerate(men):
        col = COLS[i % len(COLS)]
        P = L[lb][:, C.JI["Hips"], :2]
        d.line([tx(p) for p in P[::2]], fill=col, width=2)
        a = tx(P[0])
        d.ellipse([a[0] - 4, a[1] - 4, a[0] + 4, a[1] + 4], fill=col)
        e = tx(P[-1])
        # (the end facing in the capture frame)
        ang = math.radians(m.face[-1] - men[0][2].face[0])
        b = (e[0] + 12 * math.cos(ang), e[1] - 12 * math.sin(ang))
        arrow(d, e, b, col, 2)
        for f_, _ in band:
            q = tx(P[min(f_, m.n - 1)])
            d.ellipse([q[0] - 1.5, q[1] - 1.5, q[0] + 1.5, q[1] + 1.5], fill=col)
    d.line([x0 + 8, top + CELL - 10, x0 + 8 + YD * s, top + CELL - 10], fill=INK, width=2)
    d.text((x0 + 12 + YD * s, top + CELL - 17), "1 yd", font=fXS, fill=INK)
    # the pelvis heights over time
    st = top + CELL
    d.rectangle([x0, st, x0 + CELL - 1, st + SIDE_H - 1], fill=(244, 244, 238))
    gx0, gx1, gy0, gy1 = x0 + 24, x0 + CELL - 8, st + 12, st + SIDE_H - 22
    zt = lambda z: gy1 - (min(1.25, max(0.0, z)) / 1.25) * (gy1 - gy0)
    tt = lambda f: gx0 + (f / max(1, nmax - 1)) * (gx1 - gx0)
    for z, lab in ((0.0, "0"), (0.45, ".45"), (0.85, ".85"), (1.2, "1.2")):
        d.line([gx0, zt(z), gx1, zt(z)], fill=(200, 200, 190) if z else GROUND)
        d.text((x0 + 2, zt(z) - 6), lab, font=fXS, fill=(110, 110, 110))
    for f_, what in band:
        d.line([tt(f_), gy0, tt(f_), gy1], fill=(255, 170, 60) if what else (215, 215, 205))
    for i, (lb, r, m) in enumerate(men):
        col = COLS[i % len(COLS)]
        z = m.pz
        d.line([(tt(k), zt(z[k])) for k in range(0, m.n, 1)], fill=col, width=2)
    d.text((gx0, gy1 + 4), "pelvis height (m) over %.1f s" % ((nmax - 1) / C.HZ), font=fXS, fill=INK)


def arrow(d, a, b, col, w=2):
    d.line([a, b], fill=col, width=w)
    ang = math.atan2(b[1] - a[1], b[0] - a[0])
    for s in (2.5, -2.5):
        d.line([b, (b[0] - 6 * math.cos(ang + s / 5 * 1.0), b[1] - 6 * math.sin(ang + s / 5 * 1.0))], fill=col, width=w)


def draw_cell(d, men, L, f, what, x0, y0, ppm, ppm_s, fS, fXS):
    # head: time and the key moment
    hc = (255, 214, 150) if what else (236, 236, 228)
    d.rectangle([x0, y0, x0 + CELL - 1, y0 + HEAD_H - 1], fill=hc)
    d.line([x0, y0, x0, y0 + HEAD_H + CELL + SIDE_H], fill=(200, 200, 190))
    d.text((x0 + 5, y0 + 2), "%.2f s" % (f / C.HZ), font=font(14, True), fill=INK)
    if what:
        w = what if len(what) <= 34 else what[:33] + "."
        d.text((x0 + 5, y0 + 18), w, font=fXS, fill=(120, 40, 0))
    top = y0 + HEAD_H
    # the centre: the men at this frame if they fit, else the ones within 2.5 m of P01
    pts = np.array([L[lb][min(f, m.n - 1), C.JI["Hips"], :2] for lb, _, m in men])
    if len(pts) > 1 and max(np.ptp(pts[:, 0]), np.ptp(pts[:, 1])) > CELL / ppm - 1.0:
        pts = pts[np.linalg.norm(pts - pts[0], axis=1) <= 2.5]
    cen = pts.mean(0)
    tx = lambda p: (x0 + CELL / 2 + (p[0] - cen[0]) * ppm, top + CELL / 2 - (p[1] - cen[1]) * ppm)
    # top view grid (world yards: it moves under a man who travels)
    half = CELL / 2 / ppm
    for axis in (0, 1):
        g0 = math.floor((cen[axis] - half) / YD) * YD
        for k in range(int(2 * half / YD) + 3):
            g = g0 + k * YD
            if axis == 0:
                X = x0 + CELL / 2 + (g - cen[0]) * ppm
                if x0 < X < x0 + CELL:
                    d.line([X, top, X, top + CELL], fill=GRID)
            else:
                Y = top + CELL / 2 - (g - cen[1]) * ppm
                if top < Y < top + CELL:
                    d.line([x0, Y, x0 + CELL, Y], fill=GRID)
    # side view frame
    st = top + CELL
    d.line([x0, st, x0 + CELL, st], fill=(200, 200, 190))
    gy = st + SIDE_H - 14
    sx = lambda p: (x0 + CELL / 2 + (p[0] - cen[0]) * ppm_s, gy - p[2] * ppm_s)
    hs = CELL / 2 / ppm_s
    g0 = math.floor((cen[0] - hs) / YD) * YD
    for k in range(int(2 * hs / YD) + 3):
        X = x0 + CELL / 2 + (g0 + k * YD - cen[0]) * ppm_s
        if x0 < X < x0 + CELL:
            d.line([X, gy - 4, X, gy + 4], fill=GROUND)
    d.line([x0 + 2, gy, x0 + CELL - 2, gy], fill=GROUND, width=2)
    d.text((x0 + 4, st + 2), "side (from P01's left)", font=fXS, fill=(150, 150, 140))
    # the men (farther ones first in the side view: lower y in the capture frame is nearer... draw by y descending)
    order = sorted(range(len(men)), key=lambda i: -L[men[i][0]][min(f, men[i][2].n - 1), C.JI["Hips"], 1])
    for view in ("top", "side"):
        for i in (range(len(men)) if view == "top" else order):
            lb, r, m = men[i]
            k = min(f, m.n - 1)
            gone = f > m.n - 1
            col = COLS[i % len(COLS)]
            if gone:
                col = light(col, 0.6)
            P = L[lb][k]
            T = tx if view == "top" else sx
            for a, b in BONES:
                pa, pb = T(P[C.JI[a]]), T(P[C.JI[b]])
                left = a.startswith("Left") or b.startswith("Left")
                d.line([pa, pb], fill=light(col, 0.45) if left else col, width=2 if left else 3)
            hd = T(P[C.JI["Head"]])
            rad = 0.11 * (ppm if view == "top" else ppm_s)
            d.ellipse([hd[0] - rad, hd[1] - rad, hd[0] + rad, hd[1] + rad], outline=col, width=2, fill=BG)
            # the ball, held at the chest
            if m.hold[k]:
                dl = np.linalg.norm(m.P[k, C.JI["LeftFootball"]] - m.P[k, C.JI["Spine3"]])
                dr = np.linalg.norm(m.P[k, C.JI["RightFootball"]] - m.P[k, C.JI["Spine3"]])
                bp = T(P[C.JI["LeftFootball" if dl < dr else "RightFootball"]])
                d.ellipse([bp[0] - 5, bp[1] - 3.5, bp[0] + 5, bp[1] + 3.5], fill=(150, 80, 20), outline=(60, 30, 0))
            if view == "top":
                pe = T(P[C.JI["Hips"]])
                ang = math.radians(m.face[k] - men[0][2].face[0])
                b = (pe[0] + 0.55 * ppm * math.cos(ang), pe[1] - 0.55 * ppm * math.sin(ang))
                arrow(d, pe, b, (20, 20, 20) if not gone else (170, 170, 170), 2)
                d.text((hd[0] + rad + 1, hd[1] - rad - 12), lb, font=fXS, fill=col)
            else:
                d.text((hd[0] + rad + 1, hd[1] - rad - 10), lb, font=fXS, fill=col)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--catalog", default=os.path.join(HERE, "catalog"))
    ap.add_argument("--out", default=os.path.join(LOCAL, "TAGCatalog", "sheets"))
    ap.add_argument("--cache", default=os.path.join(LOCAL, "TAGCatalog", "cache"))
    ap.add_argument("--bvh", default=os.environ.get("TAG_MOCAP_BVH", r"D:\MaddenRef\MocapPack\BVH"))
    ap.add_argument("--data", default=PROJ)
    ap.add_argument("--names", default="")
    ap.add_argument("--category", default="")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--skip-existing", action="store_true")
    a = ap.parse_args()
    side_dir = os.path.join(a.data, "RawArt", "Anim", "PackHero")
    names = set(x for x in a.names.split(",") if x)
    cats = set(x for x in a.category.split(",") if x)
    jobs = []
    for p in sorted(glob.glob(os.path.join(a.catalog, "*.json"))):
        cat = os.path.basename(p)[:-5]
        if cat not in C.CATS:
            continue
        recs = json.load(open(p, encoding="utf-8"))
        for cap, rec in recs.items():
            if names:
                if cap not in names:
                    continue
            elif cats:
                if cat not in cats:
                    continue
            elif not (rec.get("review") or rec.get("loaded")):
                continue
            outp = os.path.join(a.out, cat, cap + ".png")
            if a.skip_existing and os.path.exists(outp):
                continue
            jobs.append((cat, cap, rec, a.cache, a.bvh, side_dir, outp))
    print("%d sheets to draw -> %s" % (len(jobs), a.out), flush=True)
    import time
    t0 = time.time()
    bad = []
    if a.jobs > 1 and len(jobs) > 1:
        import multiprocessing as mp
        with mp.Pool(min(4, a.jobs)) as pool:
            for k, (cap, st) in enumerate(pool.imap_unordered(render, jobs, chunksize=4)):
                if st != "ok":
                    bad.append((cap, st))
                if (k + 1) % 500 == 0:
                    print("  %d / %d (%.0f s)" % (k + 1, len(jobs), time.time() - t0), flush=True)
    else:
        for jb in jobs:
            cap, st = render(jb)
            if st != "ok":
                bad.append((cap, st))
    print("drew %d sheets in %.0f s (%d failed)" % (len(jobs) - len(bad), time.time() - t0, len(bad)))
    for cap, st in bad[:20]:
        print("  %s: %s" % (cap, st))


if __name__ == "__main__":
    main()
