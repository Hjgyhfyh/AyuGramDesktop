#!/usr/bin/env bash
set -euo pipefail

app="$(realpath "${1:?Path to AyuGram.exe is required}")"
build_id="${2:?Windows build run ID is required}"
commit="${3:?Commit SHA is required}"
helper="${4:-}"

[[ "$build_id" =~ ^[1-9][0-9]*$ ]]
[[ -f "$app" && "$(basename "$app")" == AyuGram.exe ]]
tag="kontur-windows-$build_id"
if gh release view "$tag" --repo "$GITHUB_REPOSITORY" >/dev/null 2>&1; then
    echo "Windows release $tag already exists."
    exit 0
fi

package="$(mktemp -d)"
trap 'rm -rf "$package"' EXIT
hash="$(sha256sum "$app" | cut -d ' ' -f 1)"
zip -q -j "$package/AyuGram-Kontur-Windows-x64.zip" "$app"
printf 'AyuGram «Контур» для Windows x64.\n\nAyuGram.exe SHA256 %s\n' "$hash" > "$package/notes.md"
assets=("$package/AyuGram-Kontur-Windows-x64.zip")
if [[ -n "$helper" ]]; then
    [[ -f "$helper" && "$(basename "$helper")" == KonturUpdate.exe ]]
    assets+=("$helper")
fi

gh release create "$tag" "${assets[@]}" --repo "$GITHUB_REPOSITORY" --target "$commit" \
    --title "AyuGram Контур для Windows $build_id" --notes-file "$package/notes.md" \
    --prerelease --latest=false
