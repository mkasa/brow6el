#!/bin/bash
# Print the Homebrew formula for mkasa/homebrew-tap (Formula/brow6el.rb), which
# installs the macOS release packages built by tools/package_release.sh.
# Usage: tools/homebrew_formula.sh <tag> <SHA256SUMS file> [base URL]
set -euo pipefail

tag="$1"
sums="$2"
base="${3:-https://github.com/mkasa/brow6el/releases/download/${tag}}"

sha() {
  local s
  s="$(awk -v f="$1" '$2 == f || $2 == "*" f { print $1 }' "$sums")"
  if [ -z "$s" ]; then
    echo "homebrew_formula: $1 is not in $sums" >&2
    exit 1
  fi
  echo "$s"
}
arm_sha="$(sha brow6el-darwin-arm64.tar.gz)"
intel_sha="$(sha brow6el-darwin-amd64.tar.gz)"

cat <<RUBY
class Brow6el < Formula
  desc "Terminal web browser with Sixel/Kitty graphics, built on CEF"
  homepage "https://github.com/mkasa/brow6el"
  version "${tag#v}"
  license "MIT"

  depends_on :macos

  on_macos do
    on_arm do
      url "${base}/brow6el-darwin-arm64.tar.gz"
      sha256 "${arm_sha}"
    end
    on_intel do
      url "${base}/brow6el-darwin-amd64.tar.gz"
      sha256 "${intel_sha}"
    end
  end

  # The CEF framework and its dylibs have @rpath install IDs and are loaded by
  # explicit path. Homebrew must not rewrite them to its opt path, which does
  # not fit in their Mach-O headers.
  preserve_rpath

  def install
    prefix.install "bin", "libexec", "share"
  end

  def caveats
    <<~EOS
      brow6el renders web pages as terminal graphics, so it needs a
      Sixel- or Kitty-capable terminal (iTerm2, WezTerm, kitty, Ghostty).

      Try:
        brow6el https://example.com
    EOS
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/brow6el --version")
    assert_match "usage: brow6el-open", shell_output("#{bin}/brow6el-open --help 2>&1", 2)
  end
end
RUBY
