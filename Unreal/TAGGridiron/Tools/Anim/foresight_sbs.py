"""Side-by-side films of the foresight experiment (Game/ForesightLab.h).

A -TagForesight -TagForesightFilm=<dir> run writes every frame of both passes of each play it takes:
    <dir>/fs_<play>_A_<frame>.png   pass A, the play as the live game drew it
    <dir>/fs_<play>_B_<frame>.png   pass B, the same play rendered from its recording with every event known in advance
Both passes run on the same clock (-UseFixedTimeStep -FPS=30) from the same camera path, so frame i of A and frame i of
B show the same instant. Per play this writes, under <out>/<play>/:
    sbs_<frame>.png   A | B, labelled, each half scaled by --scale
    sheet.png         a contact sheet: every --every-th pair, one row each, with the time
    <play>.mp4        the pairs at 30 fps (when ffmpeg is on the PATH)
and with --csv <Saved/Foresight> the play's numbers (live against foresight) are printed and drawn under the sheet.

usage: python foresight_sbs.py <film dir> [--out <dir>] [--scale 0.5] [--every 6] [--csv <dir>] [--plays p01_catch,...]
"""
import argparse, csv, glob, os, re, shutil, subprocess, sys
from collections import defaultdict

from PIL import Image, ImageDraw, ImageFont

NAME = re.compile(r"fs_(?P<play>p\d+_[a-z]+)_(?P<pass>[AB])_(?P<frame>\d+)\.png$")
FPS = 30.0


def font(size):
    for f in ("arialbd.ttf", "arial.ttf", "DejaVuSans-Bold.ttf"):
        try:
            return ImageFont.truetype(f, size)
        except OSError:
            continue
    return ImageFont.load_default()


def label(img, text, sub, color):
    d = ImageDraw.Draw(img)
    f, fs = font(max(14, img.height // 28)), font(max(11, img.height // 40))
    pad = img.height // 80 + 4
    w = d.textlength(text, font=f)
    d.rectangle([0, 0, w + 2 * pad, f.size + fs.size + 3 * pad], fill=(0, 0, 0))
    d.text((pad, pad), text, font=f, fill=color)
    d.text((pad, f.size + 2 * pad), sub, font=fs, fill=(220, 220, 220))


def collect(film_dir):
    plays = defaultdict(lambda: {"A": {}, "B": {}})
    for p in glob.glob(os.path.join(film_dir, "fs_*.png")):
        m = NAME.search(os.path.basename(p))
        if m:
            plays[m["play"]][m["pass"]][int(m["frame"])] = p
    return plays


def numbers(csv_dir, play):
    """The play's rows from Saved/Foresight/*.csv (play,type,metric,live,foresight)."""
    rows = []
    if not csv_dir:
        return rows
    for p in sorted(glob.glob(os.path.join(csv_dir, "*.csv"))):
        with open(p, newline="") as fh:
            for r in csv.DictReader(fh):
                if r.get("play") == play:
                    rows.append(r)
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("film_dir")
    ap.add_argument("--out", default=None)
    ap.add_argument("--scale", type=float, default=0.5)
    ap.add_argument("--every", type=int, default=6, help="contact sheet: every n-th frame pair")
    ap.add_argument("--csv", default=None, help="Saved/Foresight: the numbers per play")
    ap.add_argument("--plays", default=None, help="only these plays (comma separated tags)")
    ap.add_argument("--no-frames", action="store_true", help="sheets and films only (no sbs_*.png kept)")
    a = ap.parse_args()
    out_root = a.out or os.path.join(a.film_dir, "sbs")
    os.makedirs(out_root, exist_ok=True)
    ffmpeg = shutil.which("ffmpeg")
    plays = collect(a.film_dir)
    only = set(a.plays.split(",")) if a.plays else None
    if not plays:
        sys.exit(f"no fs_<play>_<A|B>_<frame>.png under {a.film_dir}")
    for play in sorted(plays):
        if only and play not in only:
            continue
        fa, fb = plays[play]["A"], plays[play]["B"]
        n = min(len(fa), len(fb))
        if len(fa) != len(fb):
            print(f"{play}: A has {len(fa)} frames, B {len(fb)} - pairing the first {n}")
        if n == 0:
            print(f"{play}: a pass is missing, skipped")
            continue
        out = os.path.join(out_root, play)
        os.makedirs(out, exist_ok=True)
        ka, kb = sorted(fa)[:n], sorted(fb)[:n]
        sheet_rows = []
        for i, (ia, ib) in enumerate(zip(ka, kb)):
            A, B = Image.open(fa[ia]).convert("RGB"), Image.open(fb[ib]).convert("RGB")
            w, h = int(A.width * a.scale), int(A.height * a.scale)
            A, B = A.resize((w, h), Image.LANCZOS), B.resize((w, h), Image.LANCZOS)
            t = i / FPS
            label(A, "A  LIVE, as played", f"{play}   {t:5.2f} s", (255, 200, 80))
            label(B, "B  FORESIGHT, planned", f"{play}   {t:5.2f} s", (120, 220, 255))
            pair = Image.new("RGB", (2 * w + 4, h), (255, 255, 255))
            pair.paste(A, (0, 0))
            pair.paste(B, (w + 4, 0))
            pair.save(os.path.join(out, f"sbs_{i:05d}.png"))
            if i % a.every == 0:
                sheet_rows.append(pair.resize((pair.width // 2, pair.height // 2), Image.LANCZOS))
        rows = numbers(a.csv, play)
        if sheet_rows:
            rw, rh = sheet_rows[0].size
            text_h = 18 * (len(rows) + 1) if rows else 0
            sheet = Image.new("RGB", (rw, rh * len(sheet_rows) + text_h), (16, 16, 16))
            for k, r in enumerate(sheet_rows):
                sheet.paste(r, (0, k * rh))
            if rows:
                d = ImageDraw.Draw(sheet)
                f = font(13)
                y = rh * len(sheet_rows) + 4
                for r in rows:
                    d.text((6, y), f"{r['metric']:<48} live {r['live']:>9}   foresight {r['foresight']:>9}", font=f, fill=(230, 230, 230))
                    y += 18
            sheet.save(os.path.join(out, "sheet.png"))
        if ffmpeg:
            mp4 = os.path.join(out_root, f"{play}.mp4")
            subprocess.run([ffmpeg, "-y", "-loglevel", "error", "-framerate", str(int(FPS)), "-i", os.path.join(out, "sbs_%05d.png"),
                            "-vf", "pad=ceil(iw/2)*2:ceil(ih/2)*2", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-crf", "18", mp4], check=False)
        if a.no_frames:
            for p in glob.glob(os.path.join(out, "sbs_*.png")):
                os.remove(p)
        print(f"{play}: {n} frame pairs -> {out}" + (f", {play}.mp4" if ffmpeg else ""))
        for r in rows:
            print(f"   {r['metric']:<48} live {r['live']:>9}   foresight {r['foresight']:>9}")


if __name__ == "__main__":
    main()
