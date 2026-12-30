# Releasing

1. Set the new version in `project(OverKey VERSION ...)` in `CMakeLists.txt` and commit.
2. Wait for CI on `master`, then `git tag vX.Y.Z && git push origin vX.Y.Z`.

The release workflow builds and tests both platforms, then publishes everything at once: the packages,
`SHA256SUMS`, a Homebrew formula and notes. The notes list the `feat:`, `fix:` and `perf:` commits
since the previous tag, so commit subjects should read well to players. Preview them with
`tools/release-notes.sh vX.Y.Z` after creating the tag locally.

## Homebrew

Every release includes `overkey.rb`. To offer `brew install young-tw/tap/overkey`:

1. Create a public repository named `homebrew-tap`.
2. Copy `overkey.rb` from the release to `Formula/overkey.rb` and push. Repeat for each release.

Copying could be automated, but the workflow would need a token with write access to the second
repository. The official homebrew-core only takes projects that are already well known, and builds from source.

The game keeps maps, settings and scores in the folder it is started from. That suits an unpacked archive,
less so a command on the `PATH`; a fixed data folder would be a good change before promoting the tap.

## macOS notarization

Not worth it yet:

- It needs the Apple Developer Program (99 USD per year), a Developer ID certificate, and five or so
  secrets in the repository.
- A bare command-line binary cannot have the notarization ticket stapled to it, so macOS still checks
  online the first time. Avoiding that means shipping a signed `.pkg` or `.dmg`.
- Homebrew does not quarantine what a formula downloads, so a tap removes the warning for free.

If it becomes worthwhile: sign with `codesign --options runtime --timestamp`, submit the `.zip` with
`xcrun notarytool submit --wait`, and check the result with `spctl`.
