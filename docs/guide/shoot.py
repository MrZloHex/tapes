#!/usr/bin/env python3
"""Re-shoots the guide's screenshots in a given style, from copies of the demo libraries.
    python3 shoot.py STYLE [NAME...]        STYLE: deck (to check against the originals) or light
Raw shots go to light/raw-STYLE/NAME.png; the crops for the guide to light/q-STYLE/, and for
the light style, 256-colour copies to ql/ (what build.py embeds)."""
import os, sys, shutil, subprocess, pathlib
from PIL import Image

# demo libraries (read only): a folder with home/Documents/<Tapes|Rec2|Rv>, given in TAPES_GUIDE_DEMO
G = pathlib.Path(os.environ.get("TAPES_GUIDE_DEMO", "guide-demo"))
H = pathlib.Path(__file__).resolve().parent / "light"
TAPES = str(pathlib.Path(__file__).resolve().parents[2] / "build" / "tapes")
AUTO = "clean_auto=1\n"

# name: (library, size, args, settings seed)
SHOTS = {
    "lib-t2":        ("Tapes", "1440x900", ["--tab", "library", "--select-tape", "2", "--select-note", "3"], None),
    "lib-search":    ("Tapes", "1280x800", ["--tab", "library", "--search", "garden"], None),
    "lib-trans":     ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--transcribing-demo", "40"], None),
    "lib-menu-note": ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--select-note", "3", "--menu", "note"], None),
    "lib-menu-move": ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--select-note", "3", "--menu", "move"], None),
    "lib-menu-tape": ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--menu", "tape"], None),
    "lib-q":         ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--select-note", "3", "--menu", "quality"], None),
    "lib-l":         ("Tapes", "1280x800", ["--tab", "library", "--select-tape", "2", "--select-note", "3", "--menu", "language"], None),
    "help-rv":       ("Tapes", "1280x800", ["--tab", "library", "--help-overlay"], None),
    "dock-copy":     ("Rec2", "1280x800", ["--tab", "dock", "--fake-dock", "--dock-demo", "copy"], None),
    "dock-rec":      ("Rec2", "1280x800", ["--tab", "dock", "--fake-dock", "--dock-demo", "rec"], None),
    "dock-none":     ("Rec2", "1280x800", ["--tab", "dock"], None),
    "rec-run":       ("Tapes", "1280x800", ["--tab", "record", "--feed-demo", "150"], None),
    "rec-end":       ("Tapes", "1280x800", ["--tab", "record", "--feed-demo", "92", "--feed-end"], None),
    "rec-run16":     ("Tapes", "1600x1000", ["--tab", "record", "--feed-demo", "150"], None),
    "rv-auto":       ("Rv", "1600x1000", ["--tab", "review", "--select-note", "2", "--cleaned"], AUTO),
    "rv-fmt":        ("Rv", "1600x1000", ["--tab", "review", "--menu", "format"], AUTO),
    "rv":            ("Rv", "1280x800", ["--tab", "review"], None),
}
for _sec in ("export", "library", "dock", "display"):          # Preferences, cropped to the dialog
    SHOTS["pref-" + _sec] = ("Tapes", "1280x800", ["--tab", "library", "--preferences", _sec], None)

# guide picture: (source shot, x, y, w, h)   composites are made in compose()
CROPS = {
    "library": ("lib-t2", 0, 0, 1440, 900), "toolbar": ("lib-t2", 0, 0, 1440, 44),
    "lib-search": ("lib-search", 0, 48, 970, 510), "lib-trans": ("lib-trans", 975, 455, 305, 110),
    "help": ("help-rv", 360, 72, 560, 653),
    "dock": ("dock-copy", 0, 0, 1280, 800), "dock-keys": ("dock-rec", 0, 50, 520, 40),
    "dock-none": ("dock-none", 0, 48, 1280, 225),
    "record": ("rec-run", 0, 0, 1280, 800), "rec-deck-end": ("rec-end", 274, 50, 694, 212),
    "rec-file": ("rec-run16", 5, 705, 264, 185),
    "review": ("rv-auto", 0, 0, 1600, 1000), "rv-clean": ("rv-auto", 1204, 50, 394, 697),
    "rv-toolrow": ("rv-auto", 5, 77, 1195, 32),
    "rv-save": ("rv-fmt", 980, 555, 620, 420), "rv-split": ("rv-fmt", 484, 562, 330, 360),
    "rv-tabs": ("rv", 0, 383, 1280, 30),
    "pref-export": ("pref-export", 140, 20, 1000, 759), "pref-library": ("pref-library", 140, 20, 1000, 759),
    "pref-dock": ("pref-dock", 140, 20, 1000, 759), "pref-display": ("pref-display", 140, 20, 1000, 759),
}

def shoot(name, style):
    lib, size, args, seed = SHOTS[name]
    work = H / "work"; shutil.rmtree(work, ignore_errors=True)
    home = work / "home"; (home / "Documents").mkdir(parents=True)
    shutil.copytree(G / "home" / "Documents" / lib, home / "Documents" / lib)
    st = work / "settings.txt"
    st.write_text(seed or "")
    bmp = work / "shot.bmp"
    env = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(home / ".config"),
               XDG_DATA_HOME=str(home / ".local/share"), SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    cmd = [TAPES, "--library", str(home / "Documents" / lib), "--settings", str(st), "--size", size,
           "--style", style, "--screenshot", str(bmp)] + args
    subprocess.run(cmd, env=env, check=True, timeout=300, stdout=subprocess.DEVNULL)
    out = H / f"raw-{style}" / f"{name}.png"; out.parent.mkdir(exist_ok=True)
    Image.open(bmp).convert("RGB").save(out)
    shutil.rmtree(work, ignore_errors=True)
    return out

def crops(style):
    raw, q = H / f"raw-{style}", H / f"q-{style}"
    q.mkdir(exist_ok=True)
    for pic, (src, x, y, w, h) in CROPS.items():
        Image.open(raw / f"{src}.png").crop((x, y, x + w, y + h)).save(q / f"{pic}.png")
    gut = (255, 255, 255)
    m = Image.new("RGB", (740, 225), gut)          # menus: note menu | move to tape | tape menu
    m.paste(Image.open(raw / "lib-menu-note.png").crop((330, 370, 580, 595)), (0, 0))
    m.paste(Image.open(raw / "lib-menu-move.png").crop((330, 370, 520, 595)), (270, 0))
    m.paste(Image.open(raw / "lib-menu-tape.png").crop((0, 190, 260, 415)), (480, 0))
    m.save(q / "menus.png")
    c = Image.new("RGB", (760, 400))               # ql: quality | language
    c.paste(Image.open(raw / "lib-q.png").crop((900, 400, 1280, 800)), (0, 0))
    c.paste(Image.open(raw / "lib-l.png").crop((900, 400, 1280, 800)), (380, 0))
    c.save(q / "ql.png")

def optimise(style):
    """256-colour PNGs of the crops: light -> ql/, deck -> q/ (what build.py embeds)."""
    src, out = H / f"q-{style}", H.parent / ("ql" if style == "light" else "q")
    out.mkdir(exist_ok=True)
    for f in sorted(src.glob("*.png")):
        im = Image.open(f).convert("RGB")
        im.quantize(256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.FLOYDSTEINBERG).save(out / f.name, optimize=True)

if __name__ == "__main__":
    style = sys.argv[1]
    names = sys.argv[2:] or list(SHOTS)
    for n in names:
        print(n, shoot(n, style), flush=True)
    if not sys.argv[2:]:
        crops(style)
        optimise(style)
