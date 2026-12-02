"""Work lists for the visual review of the mocap catalog, and the state of that review.

  py -3.12 -I Tools/Anim/catalog_review.py batch --priority high [--category Blocking] [--size 40] [--out <dir>]
        [--include-reviewed] [--prefix high]
      Writes <out>/<prefix>_<category or all>_<NNN>.json (default out: Tools/Anim/catalog/review/todo): each a list of
      captures - name, category, the sheet's path, the record's key measures and its review reasons - with an empty
      `result` to fill in. Captures already given a verdict (catalog/review/*.json) are left out unless
      --include-reviewed. --priority high | medium | low | queue (any priority) | all (every capture).
  py -3.12 -I Tools/Anim/catalog_review.py status        verdicts so far, by priority and verdict; files with problems
  py -3.12 -I Tools/Anim/catalog_review.py check <file>  a filled-in batch: every verdict one of the five, the fields named

A reviewer fills each item's `result` and saves the file (or a copy) as Tools/Anim/catalog/review/<batch>.json:
  title           a short name for what the capture is
  desc            one or two plain sentences: what happens on screen
  verdict         usable | mislabelled | roles-swapped | unusable | duplicate
  use             the game situations it suits (free text)
  notes           anything else
  detector_wrong  the auto tags / review reasons the sheet contradicts (list of strings, e.g. "spin", "name vs motion: ...")
Then `py -3.12 -I Tools/Anim/catalog.py --merge-only` merges them into the records (`review_result`) and summary.md.
(Files under review/todo are work lists, not verdicts: catalog.py reads only review/*.json.)
"""
import argparse
import glob
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
LOCAL = os.environ.get("LOCALAPPDATA", os.path.expanduser("~"))
CAT_DIR = os.path.join(HERE, "catalog")
SHEETS = os.path.join(LOCAL, "TAGCatalog", "sheets")
PRIO = {"high": 0, "medium": 1, "low": 2}


def records(cat_dir, cats=None):
    import catalog as C
    out = []
    for cat in C.CATS:
        if cats and cat not in cats:
            continue
        p = os.path.join(cat_dir, cat + ".json")
        if os.path.exists(p):
            for k, v in json.load(open(p, encoding="utf-8")).items():
                out.append((cat, k, v))
    return out


def brief(cat, cap, rec, sheets):
    """One capture's item for a work list: what a reviewer needs beside the sheet."""
    men = {}
    for lb, m in sorted(rec["men"].items()):
        men[lb] = {
            "role": m.get("role"), "named_role": (m.get("named_role") or {}).get("role"), "asset": m.get("asset"),
            "loaded": m.get("loaded"), "load_via": m.get("load_via"), "played": m.get("played"), "positions_seen": m.get("positions_seen"),
            "end_state": m.get("end_state"), "travel_m": m.get("travel"), "travel_dir_deg": m.get("travel_dir"), "turn_deg": m.get("turn"),
            "peak_speed": m.get("peak_speed"), "falls_s": m.get("falls"), "getups_s": m.get("getups"),
            "tags": {t: {k: v for k, v in (x.items() if isinstance(x, dict) else [])} for t, x in m.get("tags", {}).items()},
            "measures": m.get("measures"), "flags": sorted(m.get("flags", {})),
        }
    sheet = os.path.join(sheets, cat, cap + ".png")
    return {
        "capture": cap, "category": cat, "sheet": sheet, "sheet_exists": os.path.exists(sheet),
        "priority": rec.get("priority"), "loaded": rec.get("loaded"), "played": rec.get("played"), "len_s": rec.get("len"), "n_men": rec.get("n_men"),
        "auto_title": rec.get("auto_title"), "auto_desc": rec.get("auto_desc"), "review_reasons": rec.get("review", []),
        "first_contact_s": rec.get("first_contact"), "key_moments": rec.get("key_moments"), "duplicate_of": rec.get("duplicate_of"),
        "men": men,
        "result": {"title": "", "desc": "", "verdict": "", "use": "", "notes": "", "detector_wrong": []},
    }


def cmd_batch(a):
    import catalog as C
    cats = set(x for x in a.category.split(",") if x) or None
    done, _ = C.load_reviews(a.catalog)
    rows = []
    for cat, cap, rec in records(a.catalog, cats):
        pr = rec.get("priority")
        if a.priority in PRIO and pr != a.priority:
            continue
        if a.priority == "queue" and not pr:
            continue
        if not a.include_reviewed and ((cat, cap) in done or (None, cap) in done):
            continue
        rows.append((PRIO.get(pr, 3), cat, cap, rec))
    rows.sort(key=lambda x: (x[0], x[1], x[2]))
    os.makedirs(a.out, exist_ok=True)
    prefix = a.prefix or a.priority
    tag = "_".join(sorted(cats)) if cats else "all"
    files = []
    for n, i in enumerate(range(0, len(rows), a.size)):
        chunk = rows[i:i + a.size]
        name = "%s_%s_%03d" % (prefix, tag, n + 1)
        body = {"batch": name, "priority": a.priority, "how": __doc__.split("A reviewer fills", 1)[1].split("Then `", 1)[0].strip(),
                "verdicts_allowed": list(C.VERDICTS), "save_as": os.path.join(a.catalog, "review", name + ".json"),
                "items": [brief(c, k, r, a.sheets) for _, c, k, r in chunk]}
        p = os.path.join(a.out, name + ".json")
        with open(p, "w", encoding="utf-8") as f:
            json.dump(body, f, indent=1, ensure_ascii=False)
        files.append(p)
    missing = sum(1 for _, c, k, _r in rows if not os.path.exists(os.path.join(a.sheets, c, k + ".png")))
    print("%d captures -> %d batch files of up to %d in %s" % (len(rows), len(files), a.size, a.out))
    if missing:
        print("  %d have no sheet yet: py -3.12 -I Tools/Anim/catalog_sheet.py --names <...>" % missing)


def cmd_status(a):
    import collections
    import catalog as C
    done, problems = C.load_reviews(a.catalog)
    recs = records(a.catalog)
    by = collections.Counter()
    vc = collections.Counter()
    for cat, cap, rec in recs:
        r = done.get((cat, cap)) or done.get((None, cap))
        pr = rec.get("priority") or "none"
        by[(pr, bool(r))] += 1
        if r:
            vc[r.get("verdict")] += 1
    for pr in ("high", "medium", "low", "none"):
        print("%-7s reviewed %5d of %5d" % (pr, by[(pr, True)], by[(pr, True)] + by[(pr, False)]))
    print("verdicts: " + ", ".join("%s %d" % (k, v) for k, v in vc.most_common()))
    for x in problems:
        print("problem: " + x)


def cmd_check(a):
    import catalog as C
    j = json.load(open(a.file, encoding="utf-8"))
    items = j.get("items", []) if isinstance(j, dict) else j
    bad = 0
    filled = 0
    for it in items:
        r = it.get("result", it)
        if not (r.get("verdict") or r.get("title") or r.get("desc")):
            continue
        filled += 1
        why = []
        if r.get("verdict") not in C.VERDICTS:
            why.append("verdict %r" % r.get("verdict"))
        if not r.get("title"):
            why.append("no title")
        if not r.get("desc"):
            why.append("no desc")
        if not isinstance(r.get("detector_wrong", []), list):
            why.append("detector_wrong is not a list")
        if why:
            bad += 1
            print("%s: %s" % (it.get("capture"), "; ".join(why)))
    print("%d items, %d filled in, %d with problems" % (len(items), filled, bad))


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("batch")
    b.add_argument("--priority", default="high", choices=["high", "medium", "low", "queue", "all"])
    b.add_argument("--category", default="")
    b.add_argument("--size", type=int, default=40)
    b.add_argument("--out", default=os.path.join(CAT_DIR, "review", "todo"))
    b.add_argument("--prefix", default="")
    b.add_argument("--include-reviewed", action="store_true")
    b.add_argument("--catalog", default=CAT_DIR)
    b.add_argument("--sheets", default=SHEETS)
    s = sub.add_parser("status")
    s.add_argument("--catalog", default=CAT_DIR)
    c = sub.add_parser("check")
    c.add_argument("file")
    a = ap.parse_args()
    {"batch": cmd_batch, "status": cmd_status, "check": cmd_check}[a.cmd](a)


if __name__ == "__main__":
    main()
