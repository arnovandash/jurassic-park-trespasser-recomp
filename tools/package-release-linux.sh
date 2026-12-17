#!/usr/bin/env bash
# Builds the Linux AppImage for a checkout that lives on a Windows drive and copies the result into its dist/
# folder. tools/package-release.ps1 starts this through wsl.exe. Local only: nothing is published, tagged or
# uploaded. The packaging itself is tools/package-linux.sh.
#
#   tools/package-release-linux.sh [--clean] [--skip-build]
#
# A Windows drive is slow to build on and has no Unix file modes, so the sources are mirrored (only what changed) into
# ${JPT_WSL_BUILD_DIR:-${UB_WORK:-~/.cache/jurassic-park-trespasser-recomp-build}}, where tools/package-linux.sh builds and
# packages them. --skip-build also copies the canonical Linux artifact and its manifest from the checkout's
# build/linux/bin, so packaging can be validated without a full rebuild. Needs the build environment of UbuntuBuild
# (elsewhere packaging/linux/ci-deps.sh) and rsync; nothing is installed here.
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project jpt --config release -- bash "$0" "$@"
source=$(cd -- "$(dirname -- "$0")/.." && pwd)
clean=0 skip_build=0
while (($#)); do
    case $1 in
        --clean) clean=1 ;;
        --skip-build) skip_build=1 ;;
        -h|--help) sed -n '2,13p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done

step() { printf '\n==> %s\n' "$*"; }
die() { echo "ERROR: $*" >&2; exit 1; }

[[ $(uname -s) == Linux && $(uname -m) == x86_64 ]] || die 'This needs Linux x86_64 (WSL2 on a 64-bit PC).'
command -v rsync >/dev/null || die 'rsync is missing. UbuntuBuild is provisioned once for all projects (ub-doctor checks it); on another Ubuntu 20.04 machine run packaging/linux/ci-deps.sh.'

mirror=${JPT_WSL_BUILD_DIR:-${UB_WORK:-${XDG_CACHE_HOME:-$HOME/.cache}/jurassic-park-trespasser-recomp-build}}
mkdir -p "$mirror"
mirror=$(cd -- "$mirror" && pwd)
[[ $mirror != "$source" && $mirror != "$source"/* ]] || die "The build folder $mirror is inside the checkout."

step "Mirroring the sources into $mirror"
# Content, not timestamps, decides what is copied: a restored older file must still rebuild.
rsync -rl --checksum --no-times --delete --chmod=D755,F644 \
    --exclude '/.git' --exclude '/game' --exclude '/user' --exclude '/user_data' --exclude '/cache' --exclude '/logs' \
    --exclude '/saves' --exclude '/build' --exclude '/dist' --exclude '/out' --exclude '/.venv' --exclude '__pycache__' \
    "$source/" "$mirror/"
chmod +x "$mirror"/tools/*.sh "$mirror"/packaging/linux/*.sh "$mirror"/packaging/linux/AppRun

if ((skip_build)); then
    if [[ -f $source/build/linux/bin/trespasser_recomp && -f $source/build/linux/bin/trespasser_recomp.build.json ]]; then
        mkdir -p "$mirror/build/linux/bin"
        install -m755 "$source/build/linux/bin/trespasser_recomp" "$mirror/build/linux/bin/trespasser_recomp"
        install -m644 "$source/build/linux/bin/trespasser_recomp.build.json" "$mirror/build/linux/bin/trespasser_recomp.build.json"
    else
        rm -f "$mirror/build/linux/bin/trespasser_recomp" "$mirror/build/linux/bin/trespasser_recomp.build.json"
    fi
fi

cd "$mirror"
((clean)) && rm -rf build/linux-release build/appimage
rm -rf dist
args=()
((skip_build)) && args+=(--skip-build)
bash tools/package-linux.sh "${args[@]}"

shopt -s nullglob
images=(dist/*.AppImage)
((${#images[@]} == 1)) || die "Expected one AppImage in $mirror/dist, found ${#images[@]}"
step 'Starting the AppImage headless in every start mode (packaging/linux/smoke-test.sh)'
bash packaging/linux/smoke-test.sh "${images[0]}"

step "Copying the AppImage into $source/dist"
mkdir -p "$source/dist"
name=$(basename -- "${images[0]}" .AppImage)
rm -rf "$source/dist/$name.AppImage" "$source/dist/$name.AppImage.sha256" "$source/dist/$name-symbols"
cp -- "dist/$name.AppImage" "dist/$name.AppImage.sha256" "$source/dist/"
[[ -d dist/$name-symbols ]] && cp -r -- "dist/$name-symbols" "$source/dist/"
(cd "$source/dist" && sha256sum -c "$name.AppImage.sha256")
printf '\nLinux AppImage: %s\n' "$source/dist/$name.AppImage"
