#!/usr/bin/env python3
"""Builds docs/user-guide.html (English and Russian, dark and light, in one page).

    python3 docs/guide/build.py            (writes docs/user-guide.html)
    python3 docs/guide/build.py OUT.html

Sources, next to this script:
  shell.html   the page: styles, top bar, cover, script (written by make_shell.py).
               Placeholders {{fonts}}, {{images}}, {{cover_shot}}, {{en}}, {{ru}}.
  en.html      the English text;  ru.html  the Russian text (same ids, same chapters).
  q/NAME.png   the screenshots in the Tape deck style (dark theme);
  ql/NAME.png  the same in the Light desk style (light theme; made by shoot.py).
               Each is embedded once and shared by both languages.
  fonts/*.woff2  subset fonts, fonts/ttf/*.ttf  the same for the glyph check (make_fonts.sh).

In en.html and ru.html:
  <h2 class="ch" id="ID">Title</h2>   a chapter: numbered in order, listed in the contents.
  {{n ID}}                             the number of chapter ID (for "chapter 4" / "глава 4").
  {{img NAME|alt text|caption|class}}  a screenshot (class optional: wide, small, tiny).
  {{toc}}                              where the contents (sidebar) goes.
Ids in ru.html are written as in en.html; the build prefixes them with "ru-".

Checks (the build stops on any): broken internal links, chapters that differ between the
languages, placeholders left, a screenshot missing in either theme, and any character that
the font meant to draw it does not have (so no system fallback font is ever used).
"""
import base64, re, sys, struct, pathlib, html as H
from fontTools.ttLib import TTFont

here = pathlib.Path(__file__).resolve().parent
out = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else here.parent / "user-guide.html"

def cmap(name):
    return set(TTFont(here / "fonts" / "ttf" / (name + ".ttf")).getBestCmap())
INTER = cmap("inter-400") & cmap("inter-600")
BARLOW = cmap("barlow-400") & cmap("barlow-600")
MONO = cmap("jbmono-400")

used = {}            # screenshot name -> (w, h)
def size(path):
    data = path.read_bytes()
    return struct.unpack(">II", data[16:24])

def shot(name, alt, cls="shot"):
    d, l = here / "q" / (name + ".png"), here / "ql" / (name + ".png")
    for p in (d, l):
        if not p.exists():
            sys.exit(f"missing screenshot {p}")
    w, h = size(d)
    if size(l) != (w, h):
        sys.exit(f"{name}: the dark and light pictures differ in size")
    used[name] = (w, h)
    return (f'<span class="{cls} i-{name}" role="img" aria-label="{H.escape(alt, quote=True)}" '
            f'style="--w:{w}px;aspect-ratio:{w}/{h}"></span>')

def fig(m):
    parts = [p.strip() for p in m.group(1).split("|")]
    name, alt, cap = parts[0], parts[1], parts[2]
    cls = parts[3] if len(parts) > 3 else ""
    c = f' class="{cls}"' if cls else ""
    return f'<figure{c}>{shot(name, alt)}<figcaption>{cap}</figcaption></figure>'

def barlow_safe(text, where):
    """Text set in Barlow: English only; signs Barlow lacks go to Inter on purpose."""
    out = []
    for ch in re.split(r"(<[^>]+>|&[#\w]+;)", text):
        if not ch or ch.startswith("<"):
            out.append(ch); continue
        s = H.unescape(ch)
        if re.search(r"[\u0400-\u04ff]", s):
            sys.exit(f"Cyrillic in Barlow text ({where}): {s!r}")
        if all(ord(c) in BARLOW for c in s):
            out.append(ch); continue
        out.append("".join(c if ord(c) in BARLOW else f'<span class="gx">{H.escape(c)}</span>' for c in s))
    return "".join(out)

def barlow_spans(body, where):
    body = re.sub(r'(<span class="(?:ui|ui nw|rk)">)(.*?)(</span>)',
                  lambda m: m.group(1) + barlow_safe(m.group(2), where) + m.group(3), body)
    body = re.sub(r'(<div><b>)(.*?)(</b>)',                       # the flow cards' titles
                  lambda m: m.group(1) + barlow_safe(m.group(2), where) + m.group(3), body)
    return body

CH = re.compile(r'<h2 class="ch( first)?" id="([^"]+)">(.*?)</h2>', re.S)

def build_lang(src, lang):
    chapters = []
    def number(m):
        chapters.append((m.group(2), m.group(3)))
        n = len(chapters)
        word = "Chapter" if lang == "en" else "Глава"
        return (f'<h2 class="ch{m.group(1) or ""}" id="{m.group(2)}"><span class="num">{word} <b>{n}</b></span>'
                f'<span class="t">{m.group(3)}</span></h2>')
    body = CH.sub(number, src)
    nums = {cid: i + 1 for i, (cid, _) in enumerate(chapters)}
    def ref(m):
        if m.group(1) not in nums:
            sys.exit(f"{lang}: no chapter '{m.group(1)}'")
        return str(nums[m.group(1)])
    body = re.sub(r"\{\{n ([\w-]+)\}\}", ref, body)
    head = "Contents" if lang == "en" else "Содержание"
    foot = ("Click a picture to see it large. Printing prints this language only, always light."
            if lang == "en" else
            "Нажмите на картинку, чтобы увеличить её. Печатается только выбранный язык, всегда в светлом виде.")
    items = "\n".join(
        f'<li><a href="#{cid}"><span class="n">{i + 1}</span><span>{re.sub(r"<[^>]+>", "", t)}</span></a></li>'
        for i, (cid, t) in enumerate(chapters))
    toc = (f'<nav class="toc" aria-label="{head}"><h2>{head}</h2><ol>\n{items}\n</ol>'
           f'<p class="toc-foot">{foot}</p></nav>')
    body = body.replace("{{toc}}", toc)
    body = re.sub(r"\{\{img ([^}]*)\}\}", fig, body)
    # short on-screen labels never break inside
    body = re.sub(r'<span class="ui">([^<]{1,24})</span>', r'<span class="ui nw">\1</span>', body)
    body = barlow_spans(body, lang)
    if lang == "ru":
        body = re.sub(r'\b(id|for|aria-labelledby)="(?!ru-)([^"]+)"', r'\1="ru-\2"', body)
        body = re.sub(r'href="#(?!ru-|top")([^"]+)"', r'href="#ru-\1"', body)
    ids = set(re.findall(r'\bid="([^"]+)"', body)) | {"top"}
    for h in re.findall(r'href="#([^"]+)"', body):
        if h not in ids:
            sys.exit(f"{lang}: broken link #{h}")
    return body, [c for c, _ in chapters]

def fonts_css():
    faces = [("Inter", 400, "inter-400"), ("Inter", 600, "inter-600"),
             ("Barlow SC", 400, "barlow-400"), ("Barlow SC", 600, "barlow-600"),
             ("JetBrains Mono", 400, "jbmono-400")]
    css = []
    for fam, wt, f in faces:
        b64 = base64.b64encode((here / "fonts" / (f + ".woff2")).read_bytes()).decode("ascii")
        css.append(f'@font-face {{ font-family: "{fam}"; font-weight: {wt}; font-style: normal; font-display: block; '
                   f'src: url(data:font/woff2;base64,{b64}) format("woff2"); }}')
    return "\n".join(css)

def images_css():
    rules = []
    for name in sorted(used):
        dk = base64.b64encode((here / "q" / (name + ".png")).read_bytes()).decode("ascii")
        lt = base64.b64encode((here / "ql" / (name + ".png")).read_bytes()).decode("ascii")
        rules.append(f'.i-{name} {{ --dk: url(data:image/png;base64,{dk}); --lt: url(data:image/png;base64,{lt}); }}')
    return "<style>\n/* the screenshots: --dk Tape deck (dark), --lt Light desk (light) */\n" + "\n".join(rules) + "\n</style>"

def check_glyphs(page):
    """Every character is drawn by the font its element asks for."""
    body = page[page.index("<body>"):]
    body = re.sub(r"<script.*?</script>", "", body, flags=re.S)
    for code in re.findall(r"<code>(.*?)</code>", body, flags=re.S):
        miss = {c for c in H.unescape(re.sub(r"<[^>]+>", "", code)) if ord(c) not in MONO and c not in "\n"}
        if miss:
            sys.exit(f"JetBrains Mono lacks {miss} in <code>{code}</code>")
    body = re.sub(r"<code>.*?</code>", "", body, flags=re.S)
    # text in Barlow was checked and fixed by barlow_safe(); everything else is Inter
    text = H.unescape(re.sub(r"<[^>]+>", " ", body))
    miss = sorted({c for c in text if ord(c) not in INTER and c not in "\n\t\r"})
    if miss:
        sys.exit(f"Inter lacks {[hex(ord(c)) + ' ' + c for c in miss]}")
    # CSS-generated text (step numbers, '?', arrows) is ASCII or listed here
    for c in "\u2192?":
        assert ord(c) in INTER

shell = (here / "shell.html").read_text(encoding="utf-8")
en, ch_en = build_lang((here / "en.html").read_text(encoding="utf-8"), "en")
ru, ch_ru = build_lang((here / "ru.html").read_text(encoding="utf-8"), "ru")
if ch_en != ch_ru:
    sys.exit(f"the chapters differ:\n en {ch_en}\n ru {ch_ru}")
cover = f'<figure class="cover-shot">{shot("library", "Tapes: LIBRARY")}</figure>'
shell = barlow_spans(shell, "shell")
page = (shell.replace("{{fonts}}", fonts_css())
             .replace("{{cover_shot}}", cover)
             .replace("{{en}}", f'<div class="lang-en" lang="en">\n{en}\n</div>')
             .replace("{{ru}}", f'<div class="lang-ru" lang="ru">\n{ru}\n</div>'))
page = page.replace("{{images}}", images_css())
left = re.findall(r"\{\{[^}]*\}\}", page)
if left:
    sys.exit(f"placeholders left: {left[:5]}")
check_glyphs(page)
out.write_text(page, encoding="utf-8")
print(out, len(page.encode("utf-8")), "bytes;", len(used), "screenshots in two themes")
