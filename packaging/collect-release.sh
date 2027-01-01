#!/bin/bash
# Make a draft release of the packages that runs of "Desktop packages" built.
#
#   GH_TOKEN=... TAG=v1.0.2 RUNS="111 222" bash packaging/collect-release.sh [--dry-run]
#
# RUNS holds the numbers of the runs, the oldest first. What a later one made replaces the
# same package of an earlier one. Each run was on the tag, or for a release and on a commit
# that the tag contains. The log lists the files that changed between that commit and the
# tag: look whether one of them belongs to a package that was not built again.
# With --dry-run everything is checked and nothing is published.
set -euo pipefail
: "${TAG:?Set TAG to the version tag}" "${RUNS:?Set RUNS to the numbers of the runs}" "${GITHUB_REPOSITORY:?Set GITHUB_REPOSITORY}"
version=$(sed -n 's/^project(FluxDesk VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
if [[ "$TAG" != "v$version" ]]; then echo "Tag $TAG does not match version $version" >&2; exit 1; fi
command -v sha256sum >/dev/null || sha256sum() { shasum -a 256 "$@"; }
mkdir artifacts release
shopt -s nullglob
for run in $RUNS; do
    IFS=$'\t' read -r name branch commit title < <(gh run view "$run" --repo "$GITHUB_REPOSITORY" \
        --json workflowName,headBranch,headSha,displayTitle --jq '[.workflowName, .headBranch, .headSha, .displayTitle] | @tsv')
    if [[ ( "$name" != "Desktop packages" && "$name" != "Android app" ) || ( "$branch" != "$TAG" && "$title" != *"for a release" ) ]]; then
        echo "Run $run ($title, $branch) did not build packages for a release" >&2; exit 1
    fi
    if [[ -z "${DRY_COMMIT:-}" ]]; then
        between=$(gh api "repos/$GITHUB_REPOSITORY/compare/$commit...$TAG" --jq '.status, (.files[]? | "    " + .filename)')
        case "${between%%$'\n'*}" in
            identical|ahead) ;;
            *) echo "$TAG does not contain $commit, which run $run built" >&2; exit 1 ;;
        esac
        echo "Run $run: $title, ${commit:0:7}. Changed up to $TAG: ${between#*$'\n'}"
    fi
    gh run download "$run" --repo "$GITHUB_REPOSITORY" --dir "run-$run"
    for dir in "run-$run"/*/; do
        artifact=$(basename "$dir")
        # Earlier attempts may have left failure logs on a successful rerun.
        case "$artifact" in
            windows-*-unsigned|macos-*-local|ubuntu-*-native|ubuntu-*-rpm|ubuntu-*-appimage|ubuntu-*-flatpak|android-*) ;;
            *) continue ;;
        esac
        rm -rf -- "artifacts/$artifact"
        mv "$dir" "artifacts/$artifact"
        echo "    $artifact"
    done
done
for dir in artifacts/*/; do
    artifact=$(basename "$dir")
    while IFS= read -r -d '' file; do
        name=$(basename "$file")
        case "$artifact" in
            windows-*-unsigned)
                arch=${artifact#windows-}; arch=${arch%-unsigned}
                suffix=win64; [[ "$arch" == arm64 ]] && suffix=win-arm64
                case "$name" in
                    FluxDesk-source.zip|FluxDesk-team-server.zip)
                        [[ "$arch" == x64 ]] || continue
                        name="${name%.zip}-$version.zip" ;;
                    # Windows never installs a package without a trusted signature, so nobody gets to download one.
                    *-unsigned.msix) continue ;;
                    *.json|SHA256SUMS.txt) name="$suffix-$name" ;;
                esac ;;
        esac
        if [[ -e "release/$name" ]]; then echo "Two packages named $name" >&2; exit 1; fi
        cp "$file" "release/$name"
    done < <(find "$dir" -type f -print0)
done
# Every package from a builder must match the checksum it wrote.
# Keep nullglob local to package discovery. A missing checksum must fail.
shopt -u nullglob
(cd release && for sum in *.sha256; do sha256sum -c "$sum"; done)
(cd release && sha256sum -- * > ../SHA256SUMS.txt)
mv SHA256SUMS.txt release/
signed=()
if [[ -n "${RELEASE_GPG_KEY:-}" ]]; then bash packaging/sign-release.sh release; fi
# The app and the website offer packages by these names.
# The notes promise signatures, so a release of FluxDesk itself needs them.
[[ "$GITHUB_REPOSITORY" != Fluxdeskk/FluxDesk ]] || signed=(--signed)
python3 packaging/release-check.py release --version "$version" ${signed[@]+"${signed[@]}"}
ls -l release
sed "s/\$version/$version/g" packaging/release-notes.md > notes.md
if [[ "${1:-}" == --dry-run ]]; then echo "Nothing was published."; exit 0; fi
gh release create "$TAG" release/* --repo "$GITHUB_REPOSITORY" --draft --verify-tag \
    --title "FluxDesk $version" --notes-file notes.md
