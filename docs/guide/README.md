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
| `shoot.py` | re-shoots screenshots with the app's headless `--screenshot` mode from demo libraries |

Build (needs Python 3 and `fontTools`):

```sh
python3 docs/guide/build.py          # writes docs/user-guide.html
```

The markup used in `en.html` and `ru.html` is described at the top of `build.py`.
`.github/workflows/pages.yml` publishes the built page on GitHub Pages.
