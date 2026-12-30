#!/bin/sh
# 產生 Homebrew formula。用法：tools/homebrew-formula.sh 0.2.0 macOS.tar.gz Linux.tar.gz
set -eu
version=$1
sha() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }
base=https://github.com/${GITHUB_REPOSITORY:-Young-TW/OverKey}/releases/download/v$version
cat <<EOF
class Overkey < Formula
  desc "Falling-rhythm game for osu!mania and Quaver maps in the terminal"
  homepage "https://github.com/${GITHUB_REPOSITORY:-Young-TW/OverKey}"
  version "$version"

  if OS.mac?
    url "$base/$(basename "$2")"
    sha256 "$(sha "$2")"
  else
    url "$base/$(basename "$3")"
    sha256 "$(sha "$3")"
  end

  on_linux do
    depends_on arch: :x86_64
  end

  def install
    bin.install "bin/overkey-tui"
  end

  def caveats
    <<~EOS
      overkey-tui reads maps/ and stores its settings and scores in the folder it is started from.
      It needs a terminal with the Kitty keyboard protocol, such as kitty or Ghostty.
    EOS
  end

  test do
    assert_match "overkey-tui", shell_output("#{bin}/overkey-tui 2>&1 </dev/null", 1)
  end
end
EOF
