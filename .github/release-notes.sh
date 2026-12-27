#!/usr/bin/env bash
# The notes of a release, to stdout:  .github/release-notes.sh v1.2.2
# What's new comes from docs/releases/<version>.md (if there is one); then the download table,
# how to open an unsigned package, and the changes since the tag before (git tags needed).
set -euo pipefail
tag="$1"
v="${tag#v}"
repo="${GITHUB_REPOSITORY:-MrZloHex/tapes}"
u="https://github.com/$repo/releases/download/$tag"
root="$(cd "$(dirname "$0")/.." && pwd)"

if [ -f "$root/docs/releases/$v.md" ]; then
  cat "$root/docs/releases/$v.md"
  echo
fi

cat <<EOF
## Download

| System | Package |
| --- | --- |
| **macOS**, Apple silicon (M1 and newer) | [tapes-$v-macOS-arm64.dmg]($u/tapes-$v-macOS-arm64.dmg) |
| **macOS**, Intel | [tapes-$v-macOS-x86_64.dmg]($u/tapes-$v-macOS-x86_64.dmg) |
| **Windows** 10/11, 64-bit | [tapes-$v-Windows-x86_64.zip]($u/tapes-$v-Windows-x86_64.zip) |
| **Linux**, x86-64 | [tapes-$v-Linux-x86_64.tar.gz]($u/tapes-$v-Linux-x86_64.tar.gz) |

### Opening it the first time

The packages are not signed, so the system warns once:

- **macOS**: drag Tapes to Applications and open it. When macOS blocks it, open System Settings → Privacy & Security and click **Open Anyway**. If it says Tapes "is damaged", run \`xattr -dr com.apple.quarantine /Applications/Tapes.app\` in Terminal.
- **Windows**: unpack the ZIP into a folder of its own and start \`tapes.exe\`. On "Windows protected your PC", click **More info**, then **Run anyway**.
- **Linux**: unpack it anywhere and start \`bin/tapes\`.

Everything runs on your computer: nothing is uploaded. How to use it: the [user guide](https://mrzlohex.github.io/tapes/) (also in the package) and the [manual](https://github.com/$repo/blob/master/docs/manual.md).
EOF

# the tag before this one, by version
prev="$(git -C "$root" tag --list 'v*' --sort=-version:refname | grep -v -- '-' | awk -v t="$tag" 'f { print; exit } $0 == t { f = 1 }')"
if [ -n "$prev" ]; then
  echo
  echo "**Full changelog**: https://github.com/$repo/compare/$prev...$tag"
fi
