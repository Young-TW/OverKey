#!/bin/sh
# 由上一個標籤到指定標籤之間的 commit 產生更新說明（Markdown）。
# 用法：tools/release-notes.sh v0.2.0
set -eu
tag=$1
previous=$(git describe --tags --abbrev=0 "$tag^" 2>/dev/null || true)
range=${previous:+$previous..}$tag

section() { # 標題、commit 類型
    lines=$(git log --reverse --no-merges --format=%s "$range" |
        sed -nE "s/^($2)(\([^)]*\))?!?: (.*)/- \3/p")
    [ -z "$lines" ] || printf '## %s\n\n%s\n\n' "$1" "$lines"
}

section "New" feat
section "Fixed" fix
section "Faster" perf

cat <<EOF
## Install

- **macOS 11+**: unpack \`OverKey-*-macOS.tar.gz\`, then run
  \`xattr -d com.apple.quarantine bin/overkey-tui\` once, because the binary is not notarized.
- **Linux x86-64**: \`.deb\`, \`.tar.gz\` or \`.zip\`.

Needs a terminal with the Kitty keyboard protocol, such as kitty or Ghostty.
EOF
[ -z "$previous" ] ||
    printf '\n**All changes**: https://github.com/%s/compare/%s...%s\n' \
        "${GITHUB_REPOSITORY:-Young-TW/OverKey}" "$previous" "$tag"
