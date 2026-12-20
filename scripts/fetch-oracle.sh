#!/usr/bin/env bash
# Put Archipelago-CC's oracle files, at the ONE commit pinned in oracle.pin, into <dest>.
# The shared submodule comes at the gitlink that commit records, so the pin is one line.
#   scripts/fetch-oracle.sh <dest>                      # CI: sparse, blob-filtered fetch from GitHub
#   scripts/fetch-oracle.sh <dest> --local <clone>      # local: git archive from a clone's objects
#                                                       # (reads the pinned commit, never a working tree)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
sha=$(tr -d '[:space:]' < "$here/oracle.pin")
dest=${1:?usage: fetch-oracle.sh <dest> [--local <clone>]}
mode=${2:-remote}
# The closure of packWorld.js, packedStepper.js, apHeader.js, ruleBytecode.js and (data format 2,
# engine 0.3.0) scripts/nesrom/nesArt.mjs, the art sources: SeedlingFont.png, decoded by
# extract-seedling-masks.mjs, and the maze's content stack (no bare imports), plus the preset worlds.
paths=(frontend/modules/nesRom frontend/modules/mazeRoom frontend/modules/procgenCore frontend/modules/procgenPipeline frontend/modules/procgenPlayer
  frontend/modules/artLibrary frontend/modules/contentPacks frontend/modules/packConcepts frontend/modules/packStructure
  frontend/modules/textLibrary frontend/modules/client/core frontend/presets/procgen_maze frontend/packs/maze scripts/nesrom scripts/procgen/reference)
files=(frontend/packs/seedling/art/sheets/SeedlingFont.png frontend/packs/packs.json
  scripts/procgen/extract-seedling-masks.mjs scripts/procgen/seedlingSource.js scripts/procgen/argvHelp.js
  scripts/procgen/argvScan.js scripts/procgen/argvStrict.js scripts/procgen/maskComments.js)
sub=frontend/modules/shared
rm -rf "${dest:?}"
mkdir -p "$dest/$sub"
if [ "$mode" = "--local" ]; then
  src=${3:?--local needs the clone path}
  git -C "$src" cat-file -e "$sha^{commit}"
  git -C "$src" archive "$sha" "${paths[@]}" "${files[@]}" | tar -x -C "$dest"
  subsha=$(git -C "$src" ls-tree "$sha" "$sub" | awk '{print $3}')
  git -C "$src/$sub" archive "$subsha" | tar -x -C "$dest/$sub"
else
  work=$(mktemp -d)
  git -C "$work" init -q outer
  git -C "$work/outer" remote add origin https://github.com/PeerInfinity/Archipelago-CC.git
  git -C "$work/outer" fetch -q --depth 1 --filter=blob:none origin "$sha"
  git -C "$work/outer" sparse-checkout set --no-cone "${paths[@]/%//}" "${files[@]}"
  git -C "$work/outer" checkout -q FETCH_HEAD
  subsha=$(git -C "$work/outer" ls-tree "$sha" "$sub" | awk '{print $3}')
  subremote=$(git -C "$work/outer" show "$sha:.gitmodules" | git config -f - --get "submodule.$sub.url")
  git -C "$work" init -q shared
  git -C "$work/shared" remote add origin "$subremote"
  git -C "$work/shared" fetch -q --depth 1 origin "$subsha"
  git -C "$work/shared" archive "$subsha" | tar -x -C "$dest/$sub"
  git -C "$work/outer" archive "$sha" "${paths[@]}" "${files[@]}" | tar -x -C "$dest"
  rm -rf "${work:?}"
fi
echo "$sha" > "$dest/.oracle-sha"
echo "$subsha" > "$dest/.oracle-shared-sha"
digest=$(cd "$dest" && find . -type f ! -name '.oracle-*' -print0 | LC_ALL=C sort -z | xargs -0 sha256sum | sha256sum | cut -c1-64)
echo "oracle: Archipelago-CC $sha (shared $subsha), $(find "$dest" -type f | wc -l) files, tree digest $digest"
