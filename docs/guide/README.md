# User guide sources

`docs/user-guide.html` is built from these files: one self-contained page (fonts and
screenshots inside) in English and Russian, with a dark and a light theme.

| File | What it is |
| --- | --- |
| `en.html`, `ru.html` | the text of each language (same chapters, same ids) |
| `shell.html` | the page around the text: styles, top bar, cover, script; written by `make_shell.py` |
| `q/`, `ql/` | the screenshots: `q/` Tape deck style (dark theme), `ql/` Light desk style (light theme) |
| `fonts/` | subsets of the app's own fonts (`make_fonts.sh`); `fonts/ttf/` for the glyph check |
| `build.py` | builds the page and checks it (links, chapters in both languages, screenshots in both themes, glyphs the fonts lack) |
| `shoot.py` | re-shoots the screenshots (both themes) and the front page's Library and Dock pictures with the app's headless `--screenshot` mode, from demo libraries it makes |

Build (needs Python 3 and `fontTools`):

```sh
python3 docs/guide/build.py          # writes docs/user-guide.html
```

To shoot the screenshots again (needs `build/tapes`, `build/tapes-cli` and Pillow; nothing goes
online, no sound device or serial port is opened, your own library and settings are not used):

```sh
export TAPES_GUIDE_DEMO=/tmp/guide-demo     # a new folder: the demo libraries go here
python3 docs/guide/shoot.py demo             # once: makes them (tapes-cli seed-demo and more)
python3 docs/guide/shoot.py deck             # q/  (the dark theme)
python3 docs/guide/shoot.py light            # ql/ (the light theme)
python3 docs/guide/shoot.py readme           # docs/readme/library.png and dock.png
```

Raw shots go to `$TAPES_GUIDE_WORK` (a temporary folder by default); only the 256-colour crops in
`q/` and `ql/` are kept. A dark and a light picture of one name must be the same size.

The markup used in `en.html` and `ru.html` is described at the top of `build.py`.
`.github/workflows/pages.yml` publishes the built page on GitHub Pages.
