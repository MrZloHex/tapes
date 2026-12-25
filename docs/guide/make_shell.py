#!/usr/bin/env python3
"""Writes shell.html (the page around the text: styles, top bar, cover, script).
Kept as a generator so the dark colour block is written once here and used twice
(for the chosen theme and for the system's choice)."""
import pathlib

here = pathlib.Path(__file__).resolve().parent

# The app's "Light desk" style (src/ui/theme.c, STYLE_LIGHT): the light theme.
LIGHT = """
  color-scheme: light;
  /* frame: top bar, cover band, cards (Light desk toolbar, app, panels, strips) */
  --frame-top: #e9e6df; --frame-bot: #e9e6df; --frame-edge: #b5b0a6; --frame-line: #cfcac0;
  --frame-text: #1f1e1b; --frame-dim: #6e6a62; --frame-accent: #c2410c;
  --cover-a: #dad6ce; --cover-b: #d6d2ca; --cover-glow: rgba(194, 65, 12, .10); --cover-hatch: rgba(0, 0, 0, .035);
  --cover-title: #1f1e1b; --cover-text: #3a3833;
  --key-a: #f7f6f3; --key-b: #ece9e3; --key-edge: #b5b0a6; --key-text: #3a3833; --key-hi: rgba(255, 255, 255, .7);
  --seg-bg: #dedad2; --seg-edge: #b5b0a6; --seg-on-bg: #c2410c; --seg-on-text: #ffffff; --seg-on-bar: #c2410c; --seg-hover: #e9e6df;
  --panel: #f7f6f3; --strip: #dedad2; --strip-text: #3a3833; --strip-edge: #cfcac0; --panel-text: #55514a;
  --led: #c2410c; --led-glow: rgba(194, 65, 12, .35); --ok: #17885a;
  --shot-edge: rgba(60, 50, 30, .35);
  --shot-shadow: 0 1px 2px rgba(60, 50, 30, .10), 0 8px 24px -8px rgba(60, 50, 30, .28);
  --cover-shadow: 0 0 0 1px rgba(60, 50, 30, .35), 0 30px 60px -24px rgba(60, 50, 30, .45);
  /* reading surface (Light desk panel and list colours) */
  --bg: #f7f6f3; --surface: #ffffff; --text: #1f1e1b; --strong: #111110; --muted: #6e6a62;
  --line: #e3dfd7; --line-2: #cfcac0; --soft: #efece6;
  --accent: #c2410c; --accent-fill: #c2410c; --accent-soft: #f6e6dc; --accent-line: #ecc2a8;
  --chip: #ece9e3; --chip-line: #d6d2ca; --chip-text: #2c2a26; --kbd: #ffffff; --kbd-line: #bebaaf;
  --tip: #17885a; --tip-bg: #edf6f0; --tip-line: #c3e0cf;
  --note: #1d6fd1; --note-bg: #edf3fb; --note-line: #c6d8ef;
  --warn: #c0392b; --warn-bg: #fbefed; --warn-line: #efc6bf;
"""

# The app's "Tape deck" style (STYLE_DECK, the default): the dark theme.
DARK = """
  color-scheme: dark;
  --frame-top: #202227; --frame-bot: #1a1b1f; --frame-edge: #060708; --frame-line: #303237;
  --frame-text: #e6e3dc; --frame-dim: #a0a3aa; --frame-accent: #ff6a1f;
  --cover-a: #141518; --cover-b: #0d0e10; --cover-glow: rgba(255, 106, 31, .13); --cover-hatch: rgba(255, 255, 255, .018);
  --cover-title: #ffffff; --cover-text: #cfccc4;
  --key-a: #2a2c31; --key-b: #212327; --key-edge: #000000; --key-text: #e6e3dc; --key-hi: rgba(255, 255, 255, .06);
  --seg-bg: #0b0c0e; --seg-edge: #000000; --seg-on-bg: linear-gradient(#45484f, #393c42); --seg-on-text: #ffffff; --seg-on-bar: #ff6a1f; --seg-hover: #191a1e;
  --panel: #1a1b1f; --strip: #15161a; --strip-text: #e6e3dc; --strip-edge: #2a2c32; --panel-text: #a0a3aa;
  --led: #ff6a1f; --led-glow: rgba(255, 106, 31, .7); --ok: #5ccb86;
  --shot-edge: rgba(0, 0, 0, .7);
  --shot-shadow: 0 1px 2px rgba(0, 0, 0, .4), 0 10px 28px -10px rgba(0, 0, 0, .7);
  --cover-shadow: 0 0 0 1px #000, 0 0 0 2px rgba(255, 255, 255, .06), 0 30px 60px -20px rgba(0, 0, 0, .85), 0 0 80px -20px rgba(255, 106, 31, .25);
  --bg: #121316; --surface: #17181c; --text: #dedbd4; --strong: #f2efe8; --muted: #9fa2a9;
  --line: #2a2c31; --line-2: #3a3d44; --soft: #1a1b1f;
  --accent: #ff8a4c; --accent-fill: #ff6a1f; --accent-soft: #2a1a10; --accent-line: #5a3420;
  --chip: #23252a; --chip-line: #34373e; --chip-text: #e6e3dc; --kbd: #26282d; --kbd-line: #44474f;
  --tip: #5ccb86; --tip-bg: #14231b; --tip-line: #24442f;
  --note: #7fbfff; --note-bg: #121c28; --note-line: #23384f;
  --warn: #ff7a70; --warn-bg: #281513; --warn-line: #4e2522;
"""

# What changes with the theme besides the colours: which theme key is lit, which pictures show.
DARK_EXTRA = """{sel} .seg label[for="t-dark"] {{ color: var(--seg-on-text); background: var(--seg-on-bg); box-shadow: inset 0 -2px 0 var(--seg-on-bar); }}
{sel} .seg label[for="t-light"] {{ color: var(--frame-dim); background: none; box-shadow: none; }}
{sel} .shot {{ background-image: var(--dk); }}"""

def dark_rules():
    # The colours sit on .page, which comes after the radio buttons: Firefox styles <html>
    # before they are parsed and does not restyle its custom properties afterwards.
    chosen = [':root[data-theme="dark"]', ':root:has(#t-dark:checked)']
    system = ':root:not([data-theme="light"]):not(:has(#t-light:checked))'
    out = [", ".join(c + " .page" for c in chosen) + " {" + DARK + "}",
           ", ".join(chosen) + " { background: #121316; color-scheme: dark; }"]
    for s in chosen:
        out.append(DARK_EXTRA.format(sel=s))
    out.append("@media (prefers-color-scheme: dark) {\n" + system + " .page {" + DARK + "}\n" +
               system + " { background: #121316; color-scheme: dark; }\n" + DARK_EXTRA.format(sel=system) + "\n}")
    return "\n".join(out)

HEAD = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="color-scheme" content="light dark">
<title>Tapes user guide</title>
<script>
/* Before the first paint: the language and the theme chosen before (or the browser's),
   so nothing flashes. The radio buttons are synced at the end of the page. */
(function () {
  var d = document.documentElement, l = null, t = null, h = location.hash;
  if (/^#ru-/.test(h)) l = "ru";
  else if (h.length > 1) l = "en";
  try { if (!l) l = localStorage.getItem("tapes-guide-lang"); t = localStorage.getItem("tapes-guide-theme"); } catch (e) {}
  if (l !== "en" && l !== "ru") {
    var langs = navigator.languages || [navigator.language || ""];
    l = /^ru\b/i.test(langs[0] || "") ? "ru" : "en";
  }
  d.setAttribute("data-lang", l);
  d.lang = l;
  if (t === "dark" || t === "light") d.setAttribute("data-theme", t);
})();
</script>
<style>
/* Typefaces: the app's own, subset to what this page uses.
   Inter (c) 2016 The Inter Project Authors; Barlow (c) 2017 The Barlow Project Authors;
   JetBrains Mono (c) 2020 The JetBrains Mono Project Authors. All under the SIL Open Font
   License 1.1 (see THIRD-PARTY-NOTICES.txt that comes with Tapes).
   Inter and JetBrains Mono cover Latin and Cyrillic. Barlow has no Cyrillic, so it is used
   only for text that is English in both languages: on-screen labels and recorder keys. */
{{fonts}}

/* ---------------------------------------------------------------- fonts and sizes */
:root {
  --sans: "Inter", system-ui, -apple-system, "Segoe UI", Roboto, "Helvetica Neue", Arial, sans-serif;
  --cond: "Barlow SC", "Inter", "Arial Narrow", system-ui, sans-serif;   /* Latin-only text */
  --mono: "JetBrains Mono", ui-monospace, "SF Mono", Menlo, Consolas, monospace;
  --col: 60rem;          /* the reading column: text, pictures and tables alike */
  --side: 17rem;         /* the contents sidebar */
  --bar: 3.25rem;        /* the top bar */
  --orange: #ff6a1f;
  --lcd-text: #18210f;
}

/* ---------------------------------------------------------------- colours: Light desk by default */
:root { background: #f7f6f3; color-scheme: light; }
.page {""" + LIGHT + """}
/* Tape deck: when chosen, or when nothing is chosen and the system is dark */
""" + dark_rules() + r"""

/* ---------------------------------------------------------------- base */
*, *::before, *::after { box-sizing: border-box; }
html { -webkit-text-size-adjust: 100%; text-size-adjust: 100%; scroll-padding-top: 4.5rem; }
body { margin: 0; }
.page {
  min-height: 100vh; background: var(--bg); color: var(--text);
  font-family: var(--sans); font-size: 17px; line-height: 1.65;
  font-feature-settings: "kern", "calt";
  -webkit-font-smoothing: antialiased; -moz-osx-font-smoothing: grayscale;
}
.sr { position: absolute; width: 1px; height: 1px; overflow: hidden; clip: rect(0 0 0 0); clip-path: inset(50%); white-space: nowrap; border: 0; margin: -1px; padding: 0; }
a { color: var(--accent); text-decoration: underline; text-decoration-thickness: 1px; text-underline-offset: .18em; text-decoration-color: color-mix(in srgb, currentColor 35%, transparent); }
a:hover { text-decoration-color: currentColor; }
strong, b { font-weight: 600; color: var(--strong); }
:focus-visible { outline: 2px solid var(--accent-fill); outline-offset: 2px; border-radius: 3px; }
.gx { font-family: var(--sans); }   /* a sign Barlow does not have (set by build.py) */

/* ---------------------------------------------------------------- language */
.lang-ru, .only-ru { display: none !important; }
html[data-lang="ru"] .lang-ru, html:has(#l-ru:checked) .lang-ru { display: block !important; }
html[data-lang="ru"] .only-ru, html:has(#l-ru:checked) .only-ru { display: revert !important; }
html[data-lang="ru"] .lang-en, html:has(#l-ru:checked) .lang-en,
html[data-lang="ru"] .only-en, html:has(#l-ru:checked) .only-en { display: none !important; }
html[data-lang="en"] .lang-en { display: block !important; }
html[data-lang="en"] .lang-ru, html[data-lang="en"] .only-ru { display: none !important; }
html[data-lang="en"] .only-en { display: revert !important; }

/* ---------------------------------------------------------------- top bar (the app's toolbar) */
.topbar {
  position: sticky; top: 0; z-index: 30;
  display: flex; align-items: center; gap: .8rem;
  height: var(--bar); padding: 0 1rem 0 1.1rem;
  background: linear-gradient(var(--frame-top), var(--frame-bot)); color: var(--frame-text);
  border-bottom: 1px solid var(--frame-edge);
  box-shadow: 0 2px 10px rgba(0, 0, 0, .12);
}
.brand { display: flex; align-items: center; gap: .55rem; color: var(--frame-accent); text-decoration: none; }
.brand svg { width: 1.6rem; height: 1.1rem; flex: none; }
.brand .word { font-family: var(--cond); font-weight: 600; font-size: 1.02rem; letter-spacing: .16em; }
.brand-sub { font-size: .9rem; color: var(--frame-dim); padding-left: .8rem; border-left: 1px solid var(--frame-line); white-space: nowrap; }
.topbar .spacer { flex: 1; }
.seg {
  display: inline-flex; padding: 2px; gap: 2px; border-radius: 4px;
  background: var(--seg-bg); border: 1px solid var(--seg-edge);
}
.seg label {
  display: inline-flex; align-items: center; justify-content: center; gap: .35rem;
  font-family: var(--sans); font-weight: 600; font-size: .7rem; letter-spacing: .1em; text-transform: uppercase; line-height: 1;
  min-width: 2.6rem; padding: .42rem .6rem .4rem; border-radius: 3px;
  color: var(--frame-dim); cursor: pointer; user-select: none;
}
.seg label svg { width: .95rem; height: .95rem; flex: none; }
.seg label:hover { color: var(--frame-text); background: var(--seg-hover); }
/* language: EN lit unless Russian is chosen */
.seg label[for="l-en"],
html[data-lang="ru"] .seg label[for="l-ru"], html:has(#l-ru:checked) .seg label[for="l-ru"] {
  color: var(--seg-on-text); background: var(--seg-on-bg); box-shadow: inset 0 -2px 0 var(--seg-on-bar);
}
html[data-lang="ru"] .seg label[for="l-en"], html:has(#l-ru:checked) .seg label[for="l-en"] {
  color: var(--frame-dim); background: none; box-shadow: none;
}
/* theme: Light lit by default; the dark rules above light Dark */
.seg label[for="t-light"] { color: var(--seg-on-text); background: var(--seg-on-bg); box-shadow: inset 0 -2px 0 var(--seg-on-bar); }
html:has(#l-en:focus-visible) .seg label[for="l-en"], html:has(#l-ru:focus-visible) .seg label[for="l-ru"],
html:has(#t-dark:focus-visible) .seg label[for="t-dark"], html:has(#t-light:focus-visible) .seg label[for="t-light"] { outline: 2px solid var(--frame-accent); outline-offset: 1px; }
.menu-btn {
  display: none; align-items: center; gap: .45rem; cursor: pointer; user-select: none;
  font-weight: 600; font-size: .74rem; letter-spacing: .1em; text-transform: uppercase;
  color: var(--key-text); padding: .38rem .65rem; border-radius: 4px; border: 1px solid var(--key-edge);
  background: linear-gradient(var(--key-a), var(--key-b));
}
.menu-btn svg { width: 1rem; height: 1rem; }
html:has(#toc-open:focus-visible) .menu-btn { outline: 2px solid var(--frame-accent); outline-offset: 1px; }

/* ---------------------------------------------------------------- cover */
.cover {
  position: relative; overflow: hidden; color: var(--cover-text);
  background:
    radial-gradient(1200px 500px at 85% 0%, var(--cover-glow), transparent 60%),
    repeating-linear-gradient(135deg, var(--cover-hatch) 0 2px, transparent 2px 6px),
    linear-gradient(var(--cover-a), var(--cover-b));
  border-bottom: 1px solid var(--frame-edge);
}
.cover-in {
  max-width: calc(var(--side) + var(--col) + 6rem); margin: 0 auto; padding: 3.4rem 2rem 3.2rem;
  display: grid; grid-template-columns: minmax(0, 1fr) minmax(0, 1.12fr); gap: 3rem; align-items: center;
}
.eyebrow {
  display: inline-flex; align-items: center; gap: .6rem; margin: 0 0 1.1rem;
  font-weight: 600; font-size: .8rem; letter-spacing: .2em; text-transform: uppercase; color: var(--frame-accent);
}
.eyebrow .led, .flow b::before, .feat h3 .led { background: var(--led); box-shadow: 0 0 8px 1px var(--led-glow); border-radius: 50%; }
.eyebrow .led { width: .5rem; height: .5rem; }
.cover h1 {
  margin: 0 0 .25rem; font-weight: 600; font-size: clamp(3rem, 6.4vw, 5rem); line-height: 1; letter-spacing: -.035em; color: var(--cover-title);
}
.cover .promise { font-size: clamp(1.1rem, 1.8vw, 1.32rem); line-height: 1.5; margin: 1.1rem 0 1.6rem; max-width: 34rem; }
.cover .promise b { color: var(--cover-title); font-weight: 600; }
.stages { display: flex; flex-wrap: wrap; gap: .45rem; align-items: center; margin: 0 0 1.5rem; padding: 0; list-style: none; }
.stages li {
  font-family: var(--cond); font-weight: 600; letter-spacing: .1em; font-size: .86rem; color: var(--key-text);
  padding: .34rem .7rem .3rem; border-radius: 3px; background: linear-gradient(var(--key-a), var(--key-b)); border: 1px solid var(--key-edge);
  box-shadow: inset 0 1px 0 var(--key-hi), inset 0 -2px 0 var(--frame-accent);
}
.stages li.arrow { background: none; border: 0; box-shadow: none; color: var(--frame-dim); padding: 0; letter-spacing: 0; font-family: var(--sans); }
.private { display: flex; gap: .55rem; align-items: center; color: var(--frame-dim); font-size: .95rem; margin: 0; }
.private svg { width: 1.1rem; height: 1.1rem; color: var(--ok); flex: none; }
.cover-shot {
  margin: 0; border-radius: 8px; overflow: hidden; line-height: 0; box-shadow: var(--cover-shadow);
  transform: perspective(1600px) rotateY(-7deg) rotateX(2deg); transform-origin: 30% 50%;
}
.cover-shot .shot { border-radius: 0; box-shadow: none; cursor: default; }

/* ---------------------------------------------------------------- layout: sidebar + reading column */
.layout { display: grid; grid-template-columns: var(--side) minmax(0, 1fr); max-width: calc(var(--side) + var(--col) + 6rem); margin: 0 auto; }
.toc {
  position: sticky; top: var(--bar); align-self: start; height: calc(100vh - var(--bar)); overflow-y: auto;
  padding: 2.2rem 1rem 2rem 1.4rem; border-right: 1px solid var(--line); font-size: .92rem;
  scrollbar-width: thin; scrollbar-color: var(--line-2) transparent;
}
.toc h2 {
  margin: 0 0 .8rem .55rem; font-weight: 600; font-size: .72rem; letter-spacing: .16em;
  text-transform: uppercase; color: var(--muted);
}
.toc ol { list-style: none; margin: 0; padding: 0; }
.toc li { margin: 0; }
.toc a {
  display: flex; gap: .6rem; align-items: baseline; padding: .36rem .55rem; border-radius: 4px;
  color: var(--text); text-decoration: none; line-height: 1.35; border-left: 2px solid transparent;
}
.toc a:hover { background: var(--soft); }
.toc a .n { font-weight: 600; color: var(--muted); min-width: 1.2rem; font-size: .8rem; font-feature-settings: "tnum"; }
.toc a[aria-current="true"] { background: var(--accent-soft); color: var(--strong); border-left-color: var(--accent-fill); border-radius: 0 4px 4px 0; }
.toc a[aria-current="true"] .n { color: var(--accent); }
.toc .toc-foot { margin: 1.4rem .55rem 0; padding-top: 1rem; border-top: 1px solid var(--line); color: var(--muted); font-size: .82rem; line-height: 1.5; }

.doc { padding: 2.6rem 3rem 6rem; min-width: 0; }
.doc > * { max-width: var(--col); }

/* ---------------------------------------------------------------- type */
h2.ch {
  margin: 5rem 0 1.4rem; padding-top: 2.4rem; border-top: 1px solid var(--line);
  font-size: clamp(1.7rem, 2.7vw, 2.15rem); line-height: 1.18; font-weight: 600; letter-spacing: -.022em; color: var(--strong);
}
h2.ch .num {
  display: flex; align-items: center; gap: .55rem; margin: 0 0 .6rem;
  font-weight: 600; font-size: .78rem; line-height: 1; letter-spacing: .2em; text-transform: uppercase; color: var(--accent);
}
h2.ch .num::before { content: ""; width: 1.6rem; height: 2px; background: var(--accent-fill); }
h2.ch .num b { color: inherit; font-weight: 600; font-feature-settings: "tnum"; }
h2.ch .t { display: block; }
h2.ch.first { margin-top: 3.4rem; }
h3 { font-size: 1.28rem; line-height: 1.3; margin: 2.6rem 0 .7rem; font-weight: 600; letter-spacing: -.01em; color: var(--strong); }
h4 {
  font-weight: 600; font-size: .8rem; letter-spacing: .14em; text-transform: uppercase;
  color: var(--muted); margin: 2rem 0 .6rem;
}
p, ul, ol, dl, table { margin: 0 0 1.05rem; }
ul, ol { padding-left: 1.35rem; }
li { margin: .32rem 0; }
li::marker { color: var(--muted); }
ul > li::marker { color: var(--accent-fill); }
li > ul, li > ol, li > table, li > .tbl { margin: .4rem 0 .5rem; }
.muted { color: var(--muted); }

/* ---------------------------------------------------------------- inline marks */
/* a label on the screen (always English: Barlow, like the app) */
.ui {
  font-family: var(--cond); font-weight: 600; font-size: .98em; letter-spacing: .02em; color: var(--chip-text);
  background: var(--chip); border: 1px solid var(--chip-line); border-radius: 3px; padding: .02em .32em .04em;
  -webkit-box-decoration-break: clone; box-decoration-break: clone; white-space: normal;
}
.ui.nw { white-space: nowrap; }
.tsub { display: block; margin-top: .2rem; font-size: .8rem; color: var(--muted); white-space: nowrap; }
/* the recorder's own keys: dark like the real ones, in both themes */
.rk {
  display: inline-block; font-family: var(--cond); font-weight: 600; font-size: .8em; letter-spacing: .12em; line-height: 1.25;
  padding: .14em .5em .1em; border-radius: 3px; white-space: nowrap; vertical-align: .06em;
  color: #f4f2ec; background: linear-gradient(#45474d, #26282c); border: 1px solid #111;
  box-shadow: inset 0 1px 0 rgba(255, 255, 255, .14), 0 1px 0 rgba(0, 0, 0, .25);
}
kbd {
  display: inline-block; min-width: 1.6em; text-align: center; white-space: nowrap; vertical-align: .05em;
  font-family: var(--sans); font-weight: 600; font-size: .78em; line-height: 1.3; color: var(--strong);
  padding: .12em .42em .1em; margin: 0 .04em; border-radius: 4px;
  background: var(--kbd); border: 1px solid var(--kbd-line); border-bottom-width: 2px;
  box-shadow: 0 1px 0 var(--kbd-line);
}
code {
  font-family: var(--mono); font-size: .84em; color: var(--strong);
  background: var(--soft); border: 1px solid var(--line); border-radius: 4px; padding: .06em .32em; overflow-wrap: anywhere;
  font-variant-ligatures: none; font-feature-settings: "liga" 0, "calt" 0;
}

/* ---------------------------------------------------------------- numbered steps */
ol.steps { list-style: none; padding: 0; counter-reset: step; margin: 1.4rem 0 1.6rem; }
ol.steps > li { counter-increment: step; position: relative; padding: .15rem 0 1.05rem 3.4rem; margin: 0; min-height: 2.6rem; }
ol.steps > li::before {
  content: counter(step); position: absolute; left: 0; top: 0;
  width: 2.3rem; height: 2.3rem; border-radius: 50%; display: grid; place-items: center;
  font-family: var(--cond); font-weight: 600; font-size: 1.22rem; color: var(--accent); line-height: 1;
  background: var(--surface); border: 2px solid var(--accent-fill); font-feature-settings: "tnum";
}
ol.steps > li::after { content: ""; position: absolute; left: calc(1.15rem - 1px); top: 2.55rem; bottom: .25rem; width: 2px; background: var(--line); }
ol.steps > li:last-child::after { display: none; }
ol.steps > li:last-child { padding-bottom: .2rem; }
ol.steps.compact > li { padding-bottom: .55rem; min-height: 2.2rem; }

/* ---------------------------------------------------------------- callouts */
.callout {
  position: relative; margin: 1.5rem 0 1.7rem; padding: .95rem 1.15rem 1rem 3.1rem;
  border: 1px solid var(--line); border-left-width: 4px; border-radius: 6px; background: var(--soft);
}
.callout > :last-child { margin-bottom: 0; }
.callout::before {
  content: ""; position: absolute; left: .95rem; top: 1.05rem; width: 1.3rem; height: 1.3rem;
  background: currentColor; color: var(--muted);
  -webkit-mask: var(--ico) center / contain no-repeat; mask: var(--ico) center / contain no-repeat;
}
.co-h { display: block; margin: 0 0 .25rem; font-weight: 600; font-size: .76rem; letter-spacing: .16em; text-transform: uppercase; }
.callout.tip  { background: var(--tip-bg);  border-color: var(--tip-line);  border-left-color: var(--tip); }
.callout.note { background: var(--note-bg); border-color: var(--note-line); border-left-color: var(--note); }
.callout.warn { background: var(--warn-bg); border-color: var(--warn-line); border-left-color: var(--warn); }
.callout.tip::before  { color: var(--tip);  --ico: url("data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' stroke='black' stroke-width='2' stroke-linecap='round' stroke-linejoin='round'%3E%3Cpath d='M9 18h6M10 22h4M12 2a7 7 0 0 0-4 12.7c.6.5 1 1.3 1 2.1V17h6v-.2c0-.8.4-1.6 1-2.1A7 7 0 0 0 12 2z'/%3E%3C/svg%3E"); }
.callout.note::before { color: var(--note); --ico: url("data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' stroke='black' stroke-width='2' stroke-linecap='round'%3E%3Ccircle cx='12' cy='12' r='10'/%3E%3Cpath d='M12 11v6M12 7.5v.01'/%3E%3C/svg%3E"); }
.callout.warn::before { color: var(--warn); --ico: url("data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' stroke='black' stroke-width='2' stroke-linecap='round' stroke-linejoin='round'%3E%3Cpath d='M10.3 3.9 1.8 18a2 2 0 0 0 1.7 3h17a2 2 0 0 0 1.7-3L13.7 3.9a2 2 0 0 0-3.4 0z'/%3E%3Cpath d='M12 9v4M12 17v.01'/%3E%3C/svg%3E"); }
.callout.tip  .co-h { color: var(--tip); }
.callout.note .co-h { color: var(--note); }
.callout.warn .co-h { color: var(--warn); }

/* ---------------------------------------------------------------- quick start + legend */
.quick {
  margin: 0 0 2rem; padding: 1.5rem 1.6rem 1.3rem; border-radius: 10px;
  background: var(--surface); border: 1px solid var(--line); border-top: 3px solid var(--accent-fill);
  box-shadow: 0 1px 2px rgba(30, 24, 12, .05), 0 12px 30px -18px rgba(30, 24, 12, .25);
}
.quick h2 { margin: 0 0 .2rem; font-size: 1.45rem; letter-spacing: -.015em; color: var(--strong); }
.quick .sub { margin: 0 0 1rem; color: var(--muted); }
.quick ol.steps { margin-bottom: .6rem; }
.quick .more { margin: 0; font-size: .95rem; }
.legend { margin: 0 0 1rem; padding: .9rem 1.2rem 1rem; border: 1px dashed var(--line-2); border-radius: 8px; font-size: .93rem; color: var(--muted); }
.legend p { display: grid; grid-template-columns: 7.2rem 1fr; gap: .9rem; align-items: baseline; margin: .45rem 0 0; line-height: 1.5; }
.legend p.lg-h { display: block; margin: 0 0 .3rem; font-weight: 600; letter-spacing: .14em; text-transform: uppercase; font-size: .74rem; }
.legend .lg-k { white-space: nowrap; }

/* ---------------------------------------------------------------- panels like the app's: the flow, the features */
.flow { display: flex; flex-wrap: wrap; align-items: stretch; gap: .6rem; margin: 1.6rem 0 1.8rem; }
.flow div {
  flex: 1 1 11rem; border-radius: 6px; overflow: hidden; background: var(--panel); color: var(--panel-text);
  border: 1px solid var(--frame-edge); box-shadow: var(--shot-shadow);
}
.flow b {
  display: block; padding: .45rem .8rem .4rem; background: var(--strip); border-bottom: 1px solid var(--strip-edge);
  font-family: var(--cond); font-weight: 600; letter-spacing: .14em; font-size: .9rem; color: var(--strip-text);
}
.flow b::before { content: ""; display: inline-block; width: .45rem; height: .45rem; margin-right: .5rem; vertical-align: .1em; }
.flow span { display: block; padding: .6rem .8rem .75rem; font-size: .92rem; line-height: 1.45; }
.flow i { align-self: center; font-style: normal; color: var(--muted); flex: 0 0 auto; font-size: 1.2rem; }

.feat-grid { columns: 2 22rem; column-gap: 1rem; margin: 1.6rem 0 2rem; }
.feat { break-inside: avoid; margin: 0 0 1rem; display: inline-block; width: 100%; border: 1px solid var(--frame-line); border-radius: 8px; background: var(--surface); overflow: hidden; }
.feat h3 {
  margin: 0; padding: .6rem .95rem .55rem; display: flex; align-items: center; gap: .55rem;
  font-weight: 600; font-size: .76rem; letter-spacing: .14em; text-transform: uppercase; line-height: 1.3;
  color: var(--strip-text); background: var(--strip); border-bottom: 1px solid var(--strip-edge);
}
.feat h3 .led { width: .45rem; height: .45rem; flex: none; }
.feat h3 .cnt { margin-left: auto; color: var(--frame-dim); font-weight: 400; letter-spacing: .04em; font-size: .8rem; text-transform: none; text-decoration: none; white-space: nowrap; }
.feat h3 .cnt:hover { color: var(--frame-accent); }
.feat h3 .cnt::after { content: " \2192"; }
.feat ul { list-style: none; margin: 0; padding: .35rem .95rem .6rem; }
.feat li { margin: 0; padding: .48rem 0; border-bottom: 1px solid var(--line); font-size: .93rem; line-height: 1.48; color: var(--muted); }
.feat li:last-child { border-bottom: 0; }
.feat li b { display: block; color: var(--strong); font-size: .98rem; margin-bottom: .05rem; }
.feat li .new {
  display: inline-block; margin-left: .4rem; padding: .1em .45em; border-radius: 3px; vertical-align: .12em;
  font-size: .66rem; letter-spacing: .12em; text-transform: uppercase; color: #fff; background: var(--accent-fill);
}

/* ---------------------------------------------------------------- pictures
   Each screenshot is stored once (build.py: .i-NAME { --dk: dark, --lt: light }) and drawn
   as the background of a sized box, so both languages share it and the theme picks it. */
figure { margin: 1.7rem 0 2rem; }
.shot {
  display: block; width: var(--w); max-width: 100%; height: auto;
  background: var(--lt) left top / contain no-repeat; border-radius: 6px;
  box-shadow: 0 0 0 1px var(--shot-edge), var(--shot-shadow); cursor: zoom-in;
  -webkit-print-color-adjust: exact; print-color-adjust: exact;
}
figure.small .shot { max-width: min(100%, 34rem); }
figure.tiny .shot { max-width: min(100%, 22rem); }
figcaption {
  margin-top: .7rem; padding-left: .8rem; border-left: 2px solid var(--line-2);
  color: var(--muted); font-size: .89rem; line-height: 1.5; max-width: 52rem;
}
figcaption strong { color: var(--text); }

/* ---------------------------------------------------------------- tables */
.tbl { margin: 1rem 0 1.5rem; border: 1px solid var(--line); border-radius: 8px; overflow: hidden; overflow-x: auto; background: var(--surface); }
.tbl table { margin: 0; }
table { border-collapse: collapse; width: 100%; font-size: .95rem; line-height: 1.5; }
th, td { text-align: left; vertical-align: top; padding: .6rem .85rem; border-bottom: 1px solid var(--line); }
tr:last-child > td { border-bottom: 0; }
th { font-weight: 600; font-size: .72rem; letter-spacing: .14em; text-transform: uppercase; color: var(--muted); background: var(--soft); white-space: nowrap; }
td:first-child { white-space: nowrap; }
td.wrap, .keys td { white-space: normal; }
.keys td:first-child { width: 13rem; }
table.prefs { table-layout: fixed; }
.prefs th:first-child { width: 14.5rem; } .prefs th:last-child { width: 9rem; }
.prefs td:last-child { white-space: normal; }
tbody tr:hover td { background: color-mix(in srgb, var(--soft) 60%, transparent); }

/* ---------------------------------------------------------------- definition lists, FAQ */
dl { margin: 0 0 1.2rem; }
dt { font-weight: 600; color: var(--strong); margin-top: 1rem; }
dd { margin: .2rem 0 0 0; padding-left: 1rem; border-left: 2px solid var(--line); }
.faq dt { position: relative; margin-top: 1.7rem; padding-left: 2.1rem; font-size: 1.04rem; line-height: 1.45; }
.faq dt::before {
  content: "?"; position: absolute; left: 0; top: .05rem; width: 1.45rem; height: 1.45rem; border-radius: 4px;
  display: grid; place-items: center; font-weight: 600; font-size: .9rem;
  background: var(--accent-soft); color: var(--accent); border: 1px solid var(--accent-line);
}
.faq dd { margin-left: .7rem; padding-left: 1.4rem; }

/* ---------------------------------------------------------------- misc */
.doc-foot { margin-top: 5rem; padding-top: 1.4rem; border-top: 1px solid var(--line); color: var(--muted); font-size: .88rem; }
.doc-foot p { margin: 0 0 .4rem; }
.viewer { border: 0; padding: 0; max-width: 100vw; max-height: 100vh; width: 100vw; height: 100vh; background: rgba(8, 9, 10, .92); }
.viewer::backdrop { background: rgba(8, 9, 10, .6); }
.viewer[open] { display: grid; place-items: center; cursor: zoom-out; }
.viewer img { max-width: 96vw; max-height: 88vh; width: auto; height: auto; border-radius: 6px; box-shadow: 0 0 0 1px #000, 0 30px 80px rgba(0, 0, 0, .7); }
.viewer p { position: fixed; left: 0; right: 0; bottom: 1rem; margin: 0; text-align: center; color: #cfccc4; font-size: .92rem; padding: 0 1rem; }
.viewer button { position: fixed; top: .8rem; right: .9rem; width: 2.4rem; height: 2.4rem; border-radius: 50%; border: 1px solid #3a3c42; background: #1a1b1f; color: #fff; font-size: 1.2rem; cursor: pointer; line-height: 1; }

/* ---------------------------------------------------------------- narrower screens */
@media (max-width: 72rem) {
  .layout { display: block; }
  .menu-btn { display: inline-flex; }
  .toc {
    display: none; position: fixed; top: var(--bar); left: 0; right: 0; height: auto; max-height: calc(100vh - var(--bar));
    z-index: 25; background: var(--surface); border-right: 0; border-bottom: 1px solid var(--line);
    box-shadow: 0 20px 40px -10px rgba(0, 0, 0, .35); padding: 1.2rem 1rem 1.4rem;
  }
  html:has(#toc-open:checked) .toc { display: block; }
  .toc ol { columns: 2 15rem; column-gap: 1rem; }
  .toc li { break-inside: avoid; }
  .doc { padding: 2rem 1.6rem 5rem; }
  .doc > * { margin-left: auto; margin-right: auto; }
  .cover-in { grid-template-columns: 1fr; gap: 2.2rem; padding: 2.6rem 1.6rem; max-width: calc(var(--col) + 3.2rem); }
  .cover-shot { transform: none; }
}
@media (max-width: 40rem) {
  .page { font-size: 16px; line-height: 1.62; }
  .topbar { gap: .5rem; padding: 0 .6rem; }
  .brand-sub { display: none; }
  .menu-btn > span { position: absolute; width: 1px; height: 1px; overflow: hidden; clip-path: inset(50%); white-space: nowrap; }
  .menu-btn { padding: .38rem .5rem; }
  .seg label { min-width: 0; padding: .42rem .5rem .4rem; }
  .seg.theme label > span { position: absolute; width: 1px; height: 1px; overflow: hidden; clip-path: inset(50%); white-space: nowrap; }
  .doc { padding: 1.4rem 1.1rem 4rem; }
  .cover-in { padding: 2rem 1.1rem 2.2rem; }
  h2.ch { margin-top: 3.6rem; padding-top: 1.6rem; }
  ol.steps > li { padding-left: 2.9rem; }
  ol.steps > li::before { width: 2rem; height: 2rem; font-size: 1.05rem; }
  ol.steps > li::after { left: calc(1rem - 1px); top: 2.2rem; }
  .callout { padding-left: 1rem; padding-top: .85rem; }
  .callout::before { position: static; display: inline-block; float: left; margin: -.05rem .4rem 0 0; width: 1.1rem; height: 1.1rem; }
  .quick { padding: 1.2rem 1.1rem 1rem; }
  td:first-child { white-space: normal; }
  th, td { padding: .5rem .6rem; }
  .keys td:first-child { width: 38%; }
  .prefs, .prefs tbody, .prefs tr, .prefs td { display: block; width: auto; }
  .prefs tr:first-child { display: none; }
  .prefs tr { padding: .55rem 0; border-bottom: 1px solid var(--line); }
  .prefs tr:last-child { border-bottom: 0; }
  .prefs td { border: 0; padding: .12rem .8rem; white-space: normal; }
  .prefs td:last-child:empty { display: none; }
  .prefs td:last-child { color: var(--muted); font-size: .88rem; }
  .lang-en .prefs td:last-child::before { content: "At first: "; }
  .lang-ru .prefs td:last-child::before { content: "Сначала: "; }
  .toc ol { columns: 1; }
  .faq dd { margin-left: 0; padding-left: 1rem; }
  .legend p { grid-template-columns: 4.8rem 1fr; gap: .7rem; }
}

/* ---------------------------------------------------------------- print: A4, light, one language */
@media print {
  @page { size: A4; margin: 16mm 15mm 18mm; }
  .page, :root[data-theme] .page, :root:has(#t-dark:checked) .page, :root:not([data-theme="light"]):not(:has(#t-light:checked)) .page {""" + LIGHT + """
    --bg: #fff; --surface: #fff; --text: #111; --strong: #000; --muted: #444; --line: #bbb; --line-2: #999; --soft: #f4f4f4;
    --accent: #b3400c; --accent-soft: #fff; --chip: #fff; --chip-line: #999; --chip-text: #000; --kbd: #fff; --kbd-line: #888;
    --tip-bg: #fff; --note-bg: #fff; --warn-bg: #fff; --shot-shadow: none; --cover-shadow: 0 0 0 1px #888;
    --cover-a: #fff; --cover-b: #fff; --cover-glow: transparent; --cover-hatch: transparent; --led-glow: transparent;
  }
  .shot, :root .shot { background-image: var(--lt) !important; box-shadow: 0 0 0 .5pt #666; }
  html { scroll-padding-top: 0; }
  :root, :root[data-theme], :root:has(#t-dark:checked), :root:not([data-theme="light"]):not(:has(#t-light:checked)) { background: #fff; }
  .page { font-size: 10.5pt; line-height: 1.45; background: #fff; color: #000; min-height: 0; }
  .topbar, .toc, .viewer, .menu-btn { display: none !important; }
  .layout { display: block; max-width: none; }
  .doc { padding: 0; }
  .doc > * { max-width: none; }
  .cover { border: 0; break-after: page; }
  .cover-in { display: block; padding: 30mm 0 0; max-width: none; }
  .cover h1 { font-size: 40pt; }
  .cover .promise { font-size: 14pt; }
  .cover-shot { transform: none; margin-top: 12mm; }
  h2.ch { break-before: page; border-top: 0; margin-top: 0; padding-top: 0; font-size: 18pt; }
  h2.ch.first { break-before: auto; margin-top: 8mm; }
  h3 { font-size: 13pt; margin-top: 6mm; }
  h3, h4, dt { break-after: avoid; }
  figure, .tbl, .callout, .flow > div, .feat, ol.steps > li, .quick, dd { break-inside: avoid; }
  .shot { max-height: 190mm; }
  figcaption { font-size: 8.5pt; }
  .tbl { border-color: #999; }
  .rk { color: #000; background: #fff; border: 1px solid #000; box-shadow: none; }
  .flow div { box-shadow: none; }
  .feat-grid { columns: 2; column-gap: 4mm; }
  .feat li { font-size: 9pt; }
  a { color: #000; text-decoration: none; }
  .quick { box-shadow: none; border-color: #999; }
  p, li, dd { orphans: 3; widows: 3; }
  * { -webkit-print-color-adjust: exact; print-color-adjust: exact; }
}
@media (prefers-reduced-motion: no-preference) { html { scroll-behavior: smooth; } }
</style>
{{images}}
</head>
<body>
<input class="sr" type="radio" name="lang" id="l-en" value="en" checked aria-label="English">
<input class="sr" type="radio" name="lang" id="l-ru" value="ru" aria-label="Русский">
<input class="sr" type="radio" name="theme" id="t-dark" value="dark" aria-label="Dark / Тёмная">
<input class="sr" type="radio" name="theme" id="t-light" value="light" aria-label="Light / Светлая">
<input class="sr" type="checkbox" id="toc-open" aria-label="Contents">
<div class="page">

<header class="topbar">
  <label class="menu-btn" for="toc-open"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2" stroke-linecap="round" aria-hidden="true"><path d="M4 6h16M4 12h16M4 18h16"/></svg><span><span class="only-en">Contents</span><span class="only-ru">Содержание</span></span></label>
  <a class="brand" href="#top" aria-label="Tapes">
    <svg viewBox="0 0 32 22" fill="none" aria-hidden="true"><rect x="1.5" y="1.5" width="29" height="19" rx="4" stroke="currentColor" stroke-width="2.4"/><circle cx="10.5" cy="11" r="3" stroke="currentColor" stroke-width="2.2"/><circle cx="21.5" cy="11" r="3" stroke="currentColor" stroke-width="2.2"/></svg>
    <span class="word">TAPES</span>
  </a>
  <span class="brand-sub"><span class="only-en">User guide</span><span class="only-ru">Руководство пользователя</span></span>
  <span class="spacer"></span>
  <div class="seg theme" role="radiogroup" aria-label="Theme / Оформление">
    <label for="t-dark" title="Dark: Tape deck / Тёмная: Tape deck"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M20 14.5A8 8 0 0 1 9.5 4a8 8 0 1 0 10.5 10.5z"/></svg><span><span class="only-en">Dark</span><span class="only-ru">Тёмная</span></span></label>
    <label for="t-light" title="Light: Light desk / Светлая: Light desk"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2" stroke-linecap="round" aria-hidden="true"><circle cx="12" cy="12" r="4"/><path d="M12 2v2M12 20v2M4.9 4.9l1.4 1.4M17.7 17.7l1.4 1.4M2 12h2M20 12h2M4.9 19.1l1.4-1.4M17.7 6.3l1.4-1.4"/></svg><span><span class="only-en">Light</span><span class="only-ru">Светлая</span></span></label>
  </div>
  <div class="seg" role="radiogroup" aria-label="Language / Язык">
    <label for="l-en" lang="en" title="English">EN</label>
    <label for="l-ru" lang="ru" title="Русский">RU</label>
  </div>
</header>

<section class="cover" id="top">
  <div class="cover-in">
    <div>
      <p class="eyebrow"><span class="led"></span><span class="only-en">User guide</span><span class="only-ru">Руководство пользователя</span></p>
      <h1>Tapes</h1>
      <p class="promise only-en">Bring the voices on your <b>Olympus L400 microcassettes</b> onto your own computer: copied, cleaned up, written down and easy to find again.</p>
      <p class="promise only-ru">Голоса с ваших <b>микрокассет Olympus&nbsp;L400</b>&nbsp;— на вашем собственном компьютере: переписанные, очищенные от шума, расшифрованные и всегда под рукой.</p>
      <ul class="stages" aria-label="RECORD, REVIEW, LIBRARY">
        <li>RECORD</li><li class="arrow" aria-hidden="true">&rarr;</li><li>REVIEW</li><li class="arrow" aria-hidden="true">&rarr;</li><li>LIBRARY</li>
      </ul>
      <p class="private"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><rect x="4" y="11" width="16" height="10" rx="2"/><path d="M8 11V7a4 4 0 0 1 8 0v4"/></svg><span class="only-en">Everything stays on this computer. Nothing is uploaded.</span><span class="only-ru">Всё остаётся на этом компьютере. Ничего не отправляется в интернет.</span></p>
    </div>
    {{cover_shot}}
  </div>
</section>

{{en}}

{{ru}}

<dialog class="viewer" id="viewer" aria-label="Picture"><button type="button" aria-label="Close">&times;</button><img alt=""><p></p></dialog>
</div>
"""

SCRIPT = r"""
<script>
(function () {
  "use strict";
  var root = document.documentElement;
  var en = document.getElementById("l-en"), ru = document.getElementById("l-ru");
  var tDark = document.getElementById("t-dark"), tLight = document.getElementById("t-light");
  var tocBox = document.getElementById("toc-open");
  var titles = { en: "Tapes user guide", ru: "Tapes: руководство пользователя" };
  function store(k, v) { try { localStorage.setItem(k, v); } catch (e) {} }

  function cur() { return ru.checked ? "ru" : "en"; }
  function pane(l) { return document.querySelector(".lang-" + l); }

  /* the theme: a choice is kept; without one the system decides (CSS) */
  var t = root.getAttribute("data-theme");
  if (t === "dark") tDark.checked = true; else if (t === "light") tLight.checked = true;
  function theme(v) { root.setAttribute("data-theme", v); store("tapes-guide-theme", v); }
  tDark.addEventListener("change", function () { theme("dark"); });
  tLight.addEventListener("change", function () { theme("light"); });

  /* the heading at the top of the window, kept while scrolling (once the language
     changes, the old text is already hidden and cannot be measured) */
  var place = null, ticking = false;
  function measure() {
    ticking = false;
    var hs = pane(cur()).querySelectorAll("h2[id], h3[id], h4[id]"), best = null;
    for (var i = 0; i < hs.length; i++) {
      if (hs[i].getBoundingClientRect().top < 120) best = hs[i]; else break;
    }
    place = best && window.scrollY > 200 ? best.id.replace(/^ru-/, "") : null;
  }
  window.addEventListener("scroll", function () {
    if (!ticking) { ticking = true; requestAnimationFrame(measure); }
  }, { passive: true });
  function apply(l, save, keepPlace) {
    var was = root.getAttribute("data-lang"), id = keepPlace && was && was !== l ? place : null;
    (l === "ru" ? ru : en).checked = true;
    root.setAttribute("data-lang", l);
    root.lang = l;
    document.title = titles[l];
    if (save) store("tapes-guide-lang", l);
    if (id) {
      var tg = document.getElementById(l === "ru" ? "ru-" + id : id);
      if (tg) { tg.scrollIntoView({ behavior: "instant", block: "start" }); history.replaceState(null, "", "#" + tg.id); }
    } else if (keepPlace && location.hash) {
      history.replaceState(null, "", location.pathname + location.search);
    }
    spy();
    measure();
  }
  en.addEventListener("change", function () { apply("en", true, true); });
  ru.addEventListener("change", function () { apply("ru", true, true); });
  window.addEventListener("hashchange", function () {
    var h = location.hash;
    if (/^#ru-/.test(h) && cur() !== "ru") apply("ru", false, false);
    else if (h.length > 1 && !/^#ru-/.test(h) && h !== "#top" && cur() !== "en") apply("en", false, false);
  });

  /* the contents menu on narrow screens closes after a choice */
  document.addEventListener("click", function (e) {
    if (e.target.closest && e.target.closest(".toc a")) tocBox.checked = false;
  });
  document.addEventListener("keydown", function (e) {
    if (e.key === "Escape" && tocBox.checked) tocBox.checked = false;
  });

  /* the chapter being read, lit in the contents */
  var io = null;
  function spy() {
    if (!("IntersectionObserver" in window)) return;
    if (io) io.disconnect();
    var p = pane(cur()), links = {}, as = p.querySelectorAll(".toc a");
    for (var i = 0; i < as.length; i++) links[as[i].getAttribute("href").slice(1)] = as[i];
    io = new IntersectionObserver(function () {
      var hs = p.querySelectorAll("h2.ch"), active = null;
      for (var i = 0; i < hs.length; i++) if (hs[i].getBoundingClientRect().top < window.innerHeight * 0.35) active = hs[i].id;
      for (var k in links) links[k].removeAttribute("aria-current");
      if (active && links[active]) links[active].setAttribute("aria-current", "true");
    }, { rootMargin: "0px 0px -60% 0px", threshold: [0, 1] });
    p.querySelectorAll("h2.ch, h3[id]").forEach(function (h) { io.observe(h); });
  }

  /* click a picture to see it large (the picture of the theme shown) */
  var dlg = document.getElementById("viewer");
  if (dlg && dlg.showModal) {
    var vi = dlg.querySelector("img"), vc = dlg.querySelector("p");
    document.addEventListener("click", function (e) {
      var s = e.target.closest && e.target.closest("figure:not(.cover-shot) .shot");
      if (!s) return;
      var m = /url\(["']?(.*?)["']?\)$/.exec(getComputedStyle(s).backgroundImage);
      if (!m) return;
      vi.src = m[1]; vi.alt = s.getAttribute("aria-label") || "";
      var cap = s.closest("figure").querySelector("figcaption");
      vc.textContent = cap ? cap.textContent : "";
      dlg.showModal();
    });
    dlg.addEventListener("click", function () { dlg.close(); });
  }

  apply(root.getAttribute("data-lang") === "ru" ? "ru" : "en", false, false);
  if (location.hash.length > 1) {
    var tg = document.getElementById(location.hash.slice(1));
    if (tg) setTimeout(function () { tg.scrollIntoView(); }, 0);
  }
})();
</script>
</body>
</html>
"""

(here / "shell.html").write_text(HEAD + SCRIPT, encoding="utf-8")
print("shell.html written")
