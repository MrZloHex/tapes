#!/usr/bin/env python3
"""Re-shoots the guide's screenshots with the app's headless --screenshot mode, from copies of
demo libraries (the app never sees the originals, nor your own library and settings).

    python3 shoot.py demo                  makes the demo libraries in $TAPES_GUIDE_DEMO
    python3 shoot.py STYLE [NAME...]       STYLE: deck (q/, the dark theme) or light (ql/)
    python3 shoot.py readme                the front page's Library and Dock pictures (docs/readme/)

Needs build/tapes and build/tapes-cli, and Python 3 with Pillow. Raw shots and crops go to
$TAPES_GUIDE_WORK (by default tapes-guide-shots in the system's temporary folder); only the
256-colour crops are written into the guide, q/ for deck and ql/ for light (what build.py embeds).
With NAMEs only those shots are taken (to look at them), and nothing in q/ or ql/ changes.

The demo libraries ($TAPES_GUIDE_DEMO/home/Documents/...):
  Tapes  tapes-cli seed-demo; Tape 02's "Untitled note 1" given a text (a proposed title), and a
         placeholder ggml-small-q5_1.bin in its models folder (an empty file of the model's size:
         Quality Balanced is installed; nothing loads it, as no shot turns speech into text)
  Rec2   empty (the Dock's Copy whole tape makes Tape 01)
  Rv     Tapes with Tape 02's side A brought in as Tape 01 side B: it waits in Review
Nothing here goes online, opens a sound device or a serial port (the dock is --fake-dock).
"""
import os, sys, shutil, sqlite3, subprocess, tempfile, pathlib
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[2]
HERE = pathlib.Path(__file__).resolve().parent
G = pathlib.Path(os.environ.get("TAPES_GUIDE_DEMO", "guide-demo")).resolve()
H = pathlib.Path(os.environ.get("TAPES_GUIDE_WORK", pathlib.Path(tempfile.gettempdir()) / "tapes-guide-shots"))
TAPES = str(ROOT / "build" / "tapes")
CLI = str(ROOT / "build" / "tapes-cli")
AUTO = "clean_auto=1\n"
DOCK_IN = ["--fake-inputs", "Tapes Dock Mono"]                    # the dock's sound, by name only
DOCK_OUT = DOCK_IN + ["--fake-outputs", "Speakers;Tapes Dock"]  # and its output, for Copy to tape

# name: (library, size, args, settings seed)
SHOTS = {
    "lib-t2":        ("Tapes", "1440x900", ["--tab", "library", "--select-tape", "2", "--select-note", "3"], None),
    "lib-prop":      ("Tapes", "1440x900", ["--tab", "library", "--select-tape", "2", "--select-note", "5"], None),
    "lib-search":    ("Tapes", "1280x800", ["--tab", "library", "--search", "garden"], None),
    "lib-trans":     ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--transcribing-demo", "40"], None),
    "lib-gpu":       ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--transcribing-demo", "0",
                                            "--gpu-first-demo"], None),
    "lib-menu-note": ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--select-note", "3", "--menu", "note"], None),
    "lib-menu-move": ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--select-note", "3", "--menu", "move"], None),
    "lib-menu-tape": ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--menu", "tape"], None),
    "lib-q":         ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--select-note", "3", "--menu", "quality"], None),
    "lib-l":         ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--select-note", "3", "--menu", "language"], None),
    "lib-doc":       ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--doc-dialog", "txt"], None),
    "help-rv":       ("Tapes", "1280x800", ["--tab", "library", "--help-overlay"], None),
    "dock-copy":     ("Rec2", "1280x1000", ["--tab", "dock", "--fake-dock", "--dock-demo", "copy"] + DOCK_IN, None),
    "dock-rec":      ("Rec2", "1280x800", ["--tab", "dock", "--fake-dock", "--dock-demo", "rec"] + DOCK_IN, None),
    "dock-none":     ("Rec2", "1280x800", ["--tab", "dock"], None),
    "dock-totape":   ("Tapes", "1280x1000", ["--tab", "dock", "--fake-dock", "--totape-demo", "copy"] + DOCK_OUT, None),
    "rec-run":       ("Tapes", "1280x800", ["--tab", "record", "--feed-demo", "150"], None),
    "rec-end":       ("Tapes", "1280x800", ["--tab", "record", "--feed-demo", "92", "--feed-end"], None),
    "rec-dock":      ("Rec2", "1280x800", ["--tab", "record", "--fake-dock", "--dock-demo", "idle"] + DOCK_IN, "dock_autoctl=1\n"),
    "rec-run16":     ("Tapes", "1600x1000", ["--tab", "record", "--feed-demo", "150"], None),
    "rv-auto":       ("Rv", "1600x1000", ["--tab", "review", "--select-note", "2", "--cleaned"], AUTO),
    "rv-fmt":        ("Rv", "1600x1000", ["--tab", "review", "--menu", "format"], AUTO),
    "rv":            ("Rv", "1280x800", ["--tab", "review"], None),
    "pref-gpu":      ("Tapes", "1280x800", ["--tab", "library", "--preferences", "speech", "--dialog-scroll", "400"], None),
}
for _sec in ("speech", "export", "library", "dock", "display"):          # Preferences, cropped to the dialog
    SHOTS["pref-" + _sec] = ("Tapes", "1280x800", ["--tab", "library", "--preferences", _sec], None)
SHOTS["pref-about"] = ("Tapes", "1280x800", ["--tab", "library", "--preferences", "about", "--update-demo", "0"], None)

# guide picture: (source shot, x, y, w, h)   composites are made in crops()
CROPS = {
    "library": ("lib-t2", 0, 0, 1440, 900), "toolbar": ("lib-t2", 0, 0, 1440, 44),
    "lib-proposed": ("lib-prop", 1097, 50, 343, 100),
    "lib-search": ("lib-search", 0, 48, 970, 510), "lib-trans": ("lib-trans", 975, 455, 305, 110),
    "lib-gpu": ("lib-gpu", 236, 508, 734, 82),
    "doc-dialog": ("lib-doc", 120, 128, 1039, 543),
    "help": ("help-rv", 140, 155, 999, 488),     # the light one is taller,
    "dock": ("dock-copy", 0, 0, 1280, 1000), "dock-keys": ("dock-rec", 0, 50, 520, 40),
    "dock-none": ("dock-none", 0, 48, 1280, 225),
    "dock-totape": ("dock-totape", 0, 522, 1280, 166),
    "record": ("rec-run", 0, 0, 1280, 800), "rec-deck-end": ("rec-end", 274, 50, 694, 212),
    "rec-auto": ("rec-dock", 274, 50, 694, 212),
    "rec-file": ("rec-run16", 5, 729, 264, 185),
    "review": ("rv-auto", 0, 0, 1600, 1000), "rv-clean": ("rv-auto", 1204, 50, 394, 697),
    "rv-toolrow": ("rv-auto", 5, 77, 1195, 32),
    "rv-save": ("rv-fmt", 980, 555, 620, 420), "rv-split": ("rv-fmt", 484, 562, 330, 360),
    "rv-tabs": ("rv", 0, 383, 1280, 30),
    "pref-speech": ("pref-speech", 140, 20, 1000, 759), "pref-gpu": ("pref-gpu", 314, 352, 820, 384),
    "pref-export": ("pref-export", 140, 20, 1000, 759), "pref-library": ("pref-library", 140, 20, 1000, 759),
    "pref-dock": ("pref-dock", 140, 20, 1000, 759), "pref-display": ("pref-display", 140, 20, 1000, 759),
    "pref-about": ("pref-about", 140, 20, 1000, 360),
}

# the front page's pictures, deck style, kept as shot (name: library, size, args)
README = {
    "library": ("Tapes", "1600x1000", ["--tab", "library", "--select-tape", "all", "--select-note", "2"]),
    "dock": ("Rec2", "1600x1000", ["--tab", "dock", "--fake-dock", "--dock-demo", "copy"] + DOCK_IN),
}
# (record.png and review.png are kept: record shows live text running, which needs a real Quick model)

def env_for(home):
    return dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(home / ".config"),
                XDG_DATA_HOME=str(home / ".local/share"), SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")

def run_tapes(lib, size, style, args, seed, out):
    """One headless frame of a copy of a demo library, with a home and settings of its own."""
    work = H / "work"; shutil.rmtree(work, ignore_errors=True)
    home = work / "home"; (home / "Documents").mkdir(parents=True)
    shutil.copytree(G / "home" / "Documents" / lib, home / "Documents" / lib)
    st = home / "settings.txt"
    st.write_text(seed or "")
    bmp = work / "shot.bmp"
    cmd = [TAPES, "--library", str(home / "Documents" / lib), "--settings", str(st), "--size", size,
           "--scale", "1", "--style", style, "--screenshot", str(bmp)] + args
    subprocess.run(cmd, env=env_for(home), check=True, timeout=300, stdout=subprocess.DEVNULL)
    out.parent.mkdir(parents=True, exist_ok=True)
    Image.open(bmp).convert("RGB").save(out)
    shutil.rmtree(work, ignore_errors=True)
    return out

def shoot(name, style):
    lib, size, args, seed = SHOTS[name]
    return run_tapes(lib, size, style, args, seed, H / f"raw-{style}" / f"{name}.png")

def crops(style):
    raw, q = H / f"raw-{style}", H / f"q-{style}"
    q.mkdir(parents=True, exist_ok=True)
    for pic, (src, x, y, w, h) in CROPS.items():
        Image.open(raw / f"{src}.png").crop((x, y, x + w, y + h)).save(q / f"{pic}.png")
    gut = (255, 255, 255)
    m = Image.new("RGB", (780, 255), gut)          # menus: note menu | move to tape | tape menu
    m.paste(Image.open(raw / "lib-menu-note.png").crop((330, 370, 600, 625)), (0, 0))
    m.paste(Image.open(raw / "lib-menu-move.png").crop((330, 370, 520, 625)), (290, 0))
    m.paste(Image.open(raw / "lib-menu-tape.png").crop((0, 190, 280, 445)), (500, 0))
    m.save(q / "menus.png")
    c = Image.new("RGB", (760, 400))               # ql: quality | language
    c.paste(Image.open(raw / "lib-q.png").crop((900, 400, 1280, 800)), (0, 0))
    c.paste(Image.open(raw / "lib-l.png").crop((900, 400, 1280, 800)), (380, 0))
    c.save(q / "ql.png")

def optimise(style):
    """256-colour PNGs of the crops: light -> ql/, deck -> q/ (what build.py embeds)."""
    src, out = H / f"q-{style}", HERE / ("ql" if style == "light" else "q")
    out.mkdir(exist_ok=True)
    for f in sorted(src.glob("*.png")):
        im = Image.open(f).convert("RGB")
        im.quantize(256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.FLOYDSTEINBERG).save(out / f.name, optimize=True)

# ---- the demo libraries ----

PROPOSED = [   # Tape 02 side B, "Untitled note 1": a text, so it proposes "Notes for the summer trip"
    (3000, 21000, "Notes for the summer trip. We leave on the twelfth of July and take the night train."),
    (24000, 52000, "Pack the tent, the blue rucksack and the camera; the films are in the top drawer."),
    (56000, 90000, "Ask the neighbours to water the garden and to take in the post while we are away."),
]
SMALL_MODEL = ("ggml-small-q5_1.bin", 190085487)

def words(text):
    return sum(any(c.isalnum() or ord(c) >= 0x80 for c in w) for w in text.split())

def give_text(lib, tape, side, title, segs):
    """As lib_transcript_replace does: the segments, has_transcript, the word count, the search index."""
    db = sqlite3.connect(lib / "tapes.db")
    with db:
        (nid,) = db.execute("SELECT n.id FROM note n JOIN side s ON s.id=n.side_id JOIN tape t ON t.id=s.tape_id"
                            " WHERE t.name=? AND s.side=? AND n.title=?", (tape, side, title)).fetchone()
        db.execute("DELETE FROM transcript_segment WHERE note_id=?", (nid,))
        db.executemany("INSERT INTO transcript_segment(note_id, t0_ms, t1_ms, text, unsure) VALUES(?,?,?,?,'')",
                       [(nid, a, b, t) for a, b, t in segs])
        db.execute("UPDATE note SET has_transcript=1, transcript_model='', transcript_lang='', transcript_at=0,"
                   " words=? WHERE id=?", (sum(words(t) for _, _, t in segs), nid))
        db.execute("DELETE FROM note_fts WHERE rowid=?", (nid,))
        db.execute("INSERT INTO note_fts(rowid, title, notes_text, tags, transcript) SELECT n.id, n.title, n.notes_text,"
                   " COALESCE((SELECT group_concat(t.name, ' ') FROM note_tag nt JOIN tag t ON t.id=nt.tag_id"
                   " WHERE nt.note_id=n.id), ''), ? FROM note n WHERE n.id=?",
                   (" ".join(t for _, _, t in segs), nid))
    db.close()

def make_demo():
    docs = G / "home" / "Documents"
    if docs.exists() and any(docs.iterdir()):
        sys.exit(f"{docs} is not empty: give TAPES_GUIDE_DEMO a new folder")
    docs.mkdir(parents=True, exist_ok=True)
    tapes = docs / "Tapes"
    subprocess.run([CLI, "seed-demo", str(tapes)], check=True, timeout=600)
    give_text(tapes, "Tape 02", "B", "Untitled note 1", PROPOSED)
    (tapes / "models").mkdir()
    with open(tapes / "models" / SMALL_MODEL[0], "wb") as f:
        f.truncate(SMALL_MODEL[1])                 # sparse: no room taken, never loaded
    (docs / "Rec2").mkdir()
    shutil.copytree(tapes, docs / "Rv")
    # Tape 02's side A brought in as Tape 01's side B: it waits in Review (kept after the run)
    work = H / "demo"; shutil.rmtree(work, ignore_errors=True)
    home = work / "home"; home.mkdir(parents=True)
    (work / "settings.txt").write_text("")
    subprocess.run([TAPES, "--library", str(docs / "Rv"), "--settings", str(work / "settings.txt"),
                    "--size", "1280x800", "--screenshot", str(work / "x.bmp"), "--select-tape", "1",
                    "--import", str(tapes / "audio" / "tape02-A.wav")],
                   env=env_for(home), check=True, timeout=600, stdout=subprocess.DEVNULL)
    shutil.rmtree(work, ignore_errors=True)
    print("demo libraries in", docs)

if __name__ == "__main__":
    what = sys.argv[1] if len(sys.argv) > 1 else ""
    if what == "demo":
        make_demo()
    elif what == "readme":
        for n, (lib, size, args) in README.items():
            out = run_tapes(lib, size, "deck", args, None, H / "readme" / f"{n}.png")
            shutil.copy(out, ROOT / "docs" / "readme" / f"{n}.png")
            print(n, ROOT / "docs" / "readme" / f"{n}.png", flush=True)
    elif what in ("deck", "light"):
        names = sys.argv[2:] or list(SHOTS)
        for n in names:
            print(n, shoot(n, what), flush=True)
        if not sys.argv[2:]:
            crops(what)
            optimise(what)
    else:
        sys.exit(__doc__)
