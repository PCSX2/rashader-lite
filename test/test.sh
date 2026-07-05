#!/bin/bash

dir="$(dirname "$0")"
exe="$(realpath "$1")"

fetch-repo() {
	repo="$1"
	outdir="$dir/$2"
	sha="$3"
	if [ ! -d "$outdir/.git" ]; then
		git clone "$repo" "$outdir" --depth 1
	fi
	git -C "$outdir" reset --hard > /dev/null 2>&1
	if ! git -C "$outdir" checkout "$sha"; then
		git -C "$outdir" fetch origin "$sha"
		git -C "$outdir" checkout "$sha"
	fi
}

if [ ! -z "$CHECKOUT" ]; then
	fetch-repo "https://github.com/libretro/slang-shaders.git" slang-shaders "$(cat "$dir/slang-shaders-commit")"
	fetch-repo "https://github.com/PCSX2/rashader-lite-test-reference.git" reference "$(cat "$dir/reference-commit")"
fi

cd "$dir/slang-shaders"

: ${PROGRESS:=--bar}

find * -name "*.slangp" -print0 | parallel $PROGRESS --halt soon,fail=1 -0 "${exe}" --lenient --dump-bindings --dump-execution-plan --no-buffer-offsets "{}" -o ../reference/"{.}.txt" || exit 1
