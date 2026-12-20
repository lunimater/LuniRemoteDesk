#!/usr/bin/env bash
# Builds LuniRemoteDesk.exe for 64-bit Windows on Linux with MinGW-w64.
# This is the build the releases are made with (see .github/workflows/build.yml).
#
#   sudo apt-get install -y g++-mingw-w64-x86-64-posix mingw-w64-tools cmake nasm pkg-config git zip
#   scripts/build-mingw.sh            # result: out/LuniRemoteDesk.exe
#
# Dependencies are downloaded once into build-mingw/ and reused on later runs.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${WORK:-$ROOT/build-mingw}"
DEPS="$WORK/deps"; PREFIX="$WORK/prefix"; OBJ="$WORK/obj"; OUT="${OUT:-$ROOT/out}"
JOBS="${JOBS:-$(nproc)}"
CC=x86_64-w64-mingw32-gcc-posix; CXX=x86_64-w64-mingw32-g++-posix
mkdir -p "$DEPS" "$PREFIX" "$OBJ" "$OUT" "$WORK/shim"

fetch() {  # fetch <dir> <url> <tag-or-commit>
  [ -d "$DEPS/$1/.git" ] && return 0
  git clone --quiet "$2" "$DEPS/$1"
  git -C "$DEPS/$1" -c advice.detachedHead=false checkout --quiet "$3"
}
fetch SDL              https://github.com/libsdl-org/SDL.git                  release-2.30.10
fetch opus             https://github.com/xiph/opus.git                       v1.5.2
fetch nv-codec-headers https://github.com/FFmpeg/nv-codec-headers.git         n12.2.72.0
fetch AMF              https://github.com/GPUOpen-LibrariesAndSDKs/AMF.git    v1.5.3
fetch FFmpeg           https://github.com/FFmpeg/FFmpeg.git                   n7.1
fetch imgui            https://github.com/ocornut/imgui.git                   v1.91.5
fetch ViGEmClient      https://github.com/nefarius/ViGEmClient.git            b66d02d

cat > "$WORK/mingw.cmake" <<TOOLCHAIN
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER $CC)
set(CMAKE_CXX_COMPILER $CXX)
set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)
set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32 $PREFIX)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
TOOLCHAIN

if [ ! -f "$PREFIX/lib/libSDL2.a" ]; then
  cmake -S "$DEPS/SDL" -B "$DEPS/SDL/build" -DCMAKE_TOOLCHAIN_FILE="$WORK/mingw.cmake" -DCMAKE_INSTALL_PREFIX="$PREFIX" \
        -DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST=OFF >/dev/null
  cmake --build "$DEPS/SDL/build" -j"$JOBS" >/dev/null
  cmake --install "$DEPS/SDL/build" >/dev/null
fi
if [ ! -f "$PREFIX/lib/libopus.a" ]; then
  cmake -S "$DEPS/opus" -B "$DEPS/opus/build" -DCMAKE_TOOLCHAIN_FILE="$WORK/mingw.cmake" -DCMAKE_INSTALL_PREFIX="$PREFIX" \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DOPUS_BUILD_PROGRAMS=OFF -DOPUS_BUILD_TESTING=OFF >/dev/null
  cmake --build "$DEPS/opus/build" -j"$JOBS" >/dev/null
  cmake --install "$DEPS/opus/build" >/dev/null
fi
# Encoder SDK headers (header-only): NVIDIA and AMD.
if [ ! -d "$PREFIX/include/ffnvcodec" ]; then make -C "$DEPS/nv-codec-headers" install PREFIX="$PREFIX" >/dev/null; fi
if [ ! -d "$PREFIX/include/AMF" ]; then mkdir -p "$PREFIX/include/AMF"; cp -r "$DEPS/AMF/amf/public/include/"* "$PREFIX/include/AMF/"; fi

# FFmpeg, LGPL configuration: only the encoders/decoders the app uses.
if [ ! -f "$PREFIX/lib/libavcodec.a" ]; then
  ( cd "$DEPS/FFmpeg" && PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig" PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig" ./configure \
      --prefix="$PREFIX" --target-os=mingw32 --arch=x86_64 --cross-prefix=x86_64-w64-mingw32- --cc=$CC --cxx=$CXX \
      --pkg-config=pkg-config --pkg-config-flags=--static --enable-static --disable-shared --disable-programs --disable-doc \
      --disable-network --disable-autodetect --disable-everything --enable-avcodec --enable-avutil --enable-swscale \
      --enable-swresample --enable-ffnvcodec --enable-nvenc --enable-amf --enable-mediafoundation --enable-d3d11va \
      --enable-libopus --enable-w32threads --enable-avformat --enable-muxer=matroska --enable-demuxer=matroska \
      --enable-protocol=file \
      --enable-encoder='h264_nvenc,hevc_nvenc,av1_nvenc,h264_amf,hevc_amf,av1_amf,h264_mf,hevc_mf,libopus' \
      --enable-decoder='h264,hevc,av1,opus,libopus' \
      --enable-hwaccel='h264_d3d11va,hevc_d3d11va,av1_d3d11va,h264_d3d11va2,hevc_d3d11va2,av1_d3d11va2' --enable-parser='h264,hevc,av1,opus' \
      --extra-cflags="-I$PREFIX/include" >/dev/null
    make -j"$JOBS" >/dev/null && make install >/dev/null )
fi

# Headers spelled with Windows' capital letters, for the case-sensitive file system here.
printf '#include <windows.h>\n' > "$WORK/shim/Windows.h"
printf '#include <setupapi.h>\n' > "$WORK/shim/SetupAPI.h"

FLAGS="-O2 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -I$PREFIX/include -I$PREFIX/include/SDL2 \
 -I$DEPS/imgui -I$DEPS/imgui/backends -I$DEPS/ViGEmClient/include -I$WORK/shim"
compile() {  # compile <source> <object> [extra flags]
  local src="$1" obj="$2"; shift 2
  if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ] || [ -n "${REBUILD:-}" ]; then $CXX $FLAGS "$@" -c "$src" -o "$obj"; fi
}
pids=()
run() { "$@" & pids+=($!); while [ "$(jobs -r | wc -l)" -ge "$JOBS" ]; do sleep 0.1; done; }
for f in imgui imgui_draw imgui_tables imgui_widgets; do run compile "$DEPS/imgui/$f.cpp" "$OBJ/imgui_$f.o" -std=c++20; done
for f in imgui_impl_sdl2 imgui_impl_sdlrenderer2; do run compile "$DEPS/imgui/backends/$f.cpp" "$OBJ/imgui_$f.o" -std=c++20; done
run compile "$DEPS/ViGEmClient/src/ViGEmClient.cpp" "$OBJ/vigem.o" -std=c++17 -fpermissive -w
# Headers change more often than this script tracks: project sources are always recompiled.
while IFS= read -r f; do
  run env REBUILD=1 bash -c "$(declare -f compile); CXX='$CXX' FLAGS='$FLAGS' compile '$f' '$OBJ/td_$(echo "${f#"$ROOT"/src/}" | tr '/' '_' | sed 's/\.cpp$//').o' -std=c++20 -Wall -Wextra -Wno-unknown-pragmas -Wno-unused-parameter -Wno-missing-field-initializers"
done < <(find "$ROOT/src" -name '*.cpp' | sort)
fail=0; for p in "${pids[@]}"; do wait "$p" || fail=1; done
[ "$fail" = 0 ] || { echo "compile failed" >&2; exit 1; }

x86_64-w64-mingw32-windres -I "$ROOT/src" -I "$ROOT/resources" "$ROOT/resources/luniremotedesk.rc" -O coff -o "$OBJ/rc.o"
FFLIBS=$(PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig" PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig" pkg-config --static --libs libavformat libavcodec libswscale libswresample libavutil | sed 's/-L[^ ]*//g')
$CXX -O2 -mwindows -static -o "$OUT/LuniRemoteDesk.exe" "$OBJ"/*.o -L"$PREFIX/lib" -lmingw32 -lSDL2main -lSDL2 $FFLIBS -lopus \
  -ld3d11 -ldxgi -lws2_32 -liphlpapi -lbcrypt -lcrypt32 -lwinmm -lole32 -loleaut32 -luser32 -lgdi32 -lshell32 -ladvapi32 \
  -lwtsapi32 -lcomdlg32 -luuid -lsetupapi -limm32 -lversion -lmfplat -lmfuuid -lstrmiids -lwindowscodecs -lwinhttp
x86_64-w64-mingw32-strip "$OUT/LuniRemoteDesk.exe"
echo "built $OUT/LuniRemoteDesk.exe"
