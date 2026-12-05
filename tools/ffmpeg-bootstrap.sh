#!/usr/bin/env bash
# A pinned, LGPL-only FFmpeg for the tests of the Smacker backend, built once into a cache outside the repository:
#   tools/ffmpeg-bootstrap.sh [--cc COMPILER] [--prefix DIR] [--jobs N]
# Prints the prefix (include/ and lib/, what -DFFMPEG_ROOT takes) on its last line and exits 0. Exit 3 when the source cannot be
# had (no network and no JPT_FFMPEG_SOURCE), 4 when it was built but is not what is pinned, 2 for a missing tool. Nothing is
# installed on the system and no sudo is used; the build is reproduced only from the commit pinned here.
#
# FFmpeg n7.1.1, built static with libavformat, libavcodec and libavutil only and nothing but the Smacker demuxer, its two
# decoders and the two PCM decoders its audio tracks use: no --enable-gpl, no --enable-nonfree, no --enable-version3, no external library, no programs. JPT_FFMPEG_SOURCE is a
# checkout of that tag (its commit is verified) for machines without network; the cache directory is JPT_FFMPEG_CACHE.
# In MSYS2's shell (Windows AMD64, run by tools\build.ps1 -Arch x64 inside Visual Studio's environment) the same pin is built
# with clang-cl against the DLL C runtime the host uses, and the libraries are named avformat.lib, avcodec.lib and avutil.lib.
set -uo pipefail

tag=n7.1.1
commit=db69d06eeeab4f46da15030a80d539efb4503ca8
url=https://github.com/FFmpeg/FFmpeg
flags_version=2
windows=0
case $(uname -s) in MINGW* | MSYS*) windows=1 ;; esac
cc=${CC:-}
prefix=
jobs=$(nproc 2>/dev/null || echo 2)
while [ $# -gt 0 ]; do
  case $1 in
    --cc) cc=$2; shift 2 ;;
    --prefix) prefix=$2; shift 2 ;;
    --jobs) jobs=$2; shift 2 ;;
    *) echo "ffmpeg-bootstrap: unknown option $1" >&2; exit 2 ;;
  esac
done
[ -n "$cc" ] || [ $windows = 0 ] || cc=clang-cl
[ -n "$cc" ] || for candidate in gcc gcc-13 gcc-12 gcc-11 clang; do command -v "$candidate" >/dev/null 2>&1 && { cc=$candidate; break; }; done
[ -n "$cc" ] || { echo "ffmpeg-bootstrap: no C compiler" >&2; exit 2; }
tools=(git make)
[ $windows = 0 ] || tools+=(lib lld-link cygpath)
for tool in "${tools[@]}"; do command -v "$tool" >/dev/null 2>&1 || { echo "ffmpeg-bootstrap: $tool is not installed" >&2; exit 2; }; done
unix_path() { if [ $windows = 1 ]; then cygpath -u "$1"; else printf '%s' "$1"; fi; }

cache=$(unix_path "${JPT_FFMPEG_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/jpt-recomp/ffmpeg}")
if [ -n "$prefix" ]; then prefix=$(unix_path "$prefix"); else prefix=$cache/$tag-${commit:0:8}-lgpl-smacker; fi
[ $windows = 0 ] || prefix=$prefix-win64
configure_flags=(
  --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-debug --disable-network
  --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample --disable-postproc
  --disable-x86asm --disable-asm
  --enable-static --disable-shared --enable-pic
  --enable-avformat --enable-avcodec --enable-avutil
  --enable-protocol=file --enable-demuxer=smacker --enable-decoder=smacker --enable-decoder=smackaud
  --enable-decoder=pcm_s16le --enable-decoder=pcm_u8
)
[ $windows = 0 ] || configure_flags+=(--toolchain=msvc --target-os=win64 --arch=x86_64 --ld=lld-link --extra-cflags=-MD)
library() { if [ $windows = 1 ]; then printf '%s' "$prefix/lib/$1.lib"; else printf '%s' "$prefix/lib/lib$1.a"; fi; }
say_prefix() { if [ $windows = 1 ]; then cygpath -m "$prefix"; else echo "$prefix"; fi; }
stamp="$tag $commit flags=$flags_version $(printf '%s ' "${configure_flags[@]}")"
[ $windows = 0 ] || stamp="$stamp macro-prefix-map"

if [ -f "$prefix/.jpt-ffmpeg-stamp" ] && [ "$(cat "$prefix/.jpt-ffmpeg-stamp")" = "$stamp" ] && [ -f "$(library avformat)" ] &&
   [ -f "$(library avcodec)" ] && [ -f "$(library avutil)" ]; then
  say_prefix
  exit 0
fi

mkdir -p "$cache" || exit 2
src=$cache/src-$tag-${commit:0:8}
if [ -n "${JPT_FFMPEG_SOURCE:-}" ]; then
  src=$(unix_path "$JPT_FFMPEG_SOURCE")
elif [ ! -d "$src/.git" ]; then
  rm -rf "$src"
  if ! timeout 600 git -c core.autocrlf=false clone --quiet --depth 1 --branch "$tag" "$url" "$src" 2>/dev/null; then
    echo "ffmpeg-bootstrap: cannot fetch $url $tag (offline?): set JPT_FFMPEG_SOURCE to a checkout of $tag" >&2
    rm -rf "$src"
    exit 3
  fi
fi
head=$(git -C "$src" rev-parse HEAD 2>/dev/null)
if [ "$head" != "$commit" ]; then
  echo "ffmpeg-bootstrap: $src is at ${head:-no commit}, not the pinned $tag ($commit)" >&2
  exit 4
fi

build=$cache/build-$tag-${commit:0:8}
rm -rf "$build" "$prefix" "$prefix.stage"
mkdir -p "$build" || exit 2
log=$build/bootstrap.log
# The prefix the libraries record is neutral and the source is reached by a relative path, so no path of this machine ends up in the
# executable; the files are staged and moved.
relative_src=$(realpath --relative-to="$build" "$src")
# configure hands clang-cl the source as an absolute Windows path, which __FILE__ would keep; clang-cl reads _CL_, which stays
# out of the configuration string the library records.
[ $windows = 0 ] || export _CL_="/clang:-fmacro-prefix-map=$(cygpath -m "$src")=ffmpeg"
if ! (cd "$build" && "$relative_src/configure" --prefix=/jpt-ffmpeg --cc="$cc" "${configure_flags[@]}" >"$log" 2>&1 &&
      make -j"$jobs" >>"$log" 2>&1 && make install DESTDIR="$prefix.stage" >>"$log" 2>&1 &&
      mv "$prefix.stage/jpt-ffmpeg" "$prefix" && rm -rf "$prefix.stage"); then
  echo "ffmpeg-bootstrap: the build failed, see $log" >&2
  tail -20 "$log" >&2
  exit 4
fi
if [ $windows = 1 ]; then
  for name in avformat avcodec avutil; do mv "$prefix/lib/lib$name.a" "$(library $name)" || exit 4; done
fi
needles=("$cache" "$src")
[ $windows = 0 ] || needles+=("$(cygpath -m "$cache")" "$(cygpath -m "$src")")
for name in avformat avcodec avutil; do
  for needle in "${needles[@]}"; do
    if grep -aqF -- "$needle" "$(library $name)"; then echo "ffmpeg-bootstrap: $(library $name) names the build folder $needle" >&2; exit 4; fi
  done
done
config=$(grep -h "^#define FFMPEG_CONFIGURATION" "$prefix/include/libavutil/ffversion.h" "$build/config.h" 2>/dev/null | head -1)
if grep -qE -- "--enable-(gpl|nonfree|version3)" <<<"$config"; then
  echo "ffmpeg-bootstrap: the build is not LGPL-only: $config" >&2
  exit 4
fi
printf '%s' "$stamp" >"$prefix/.jpt-ffmpeg-stamp"
say_prefix
