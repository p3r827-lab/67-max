#!/usr/bin/env bash
# Builds the simple-UI PokeDaisy on Windows. Run it in the "MSYS2 MINGW64" window.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
if [ "${MSYSTEM:-}" != "MINGW64" ]; then echo "Open 'MSYS2 MINGW64' from the Start menu and run this there."; exit 1; fi

pacman -S --needed --noconfirm git mingw-w64-x86_64-{gcc,cmake,make,SDL2,zlib,python}

src="$here/source"
if [ ! -d "$src" ]; then
  git -c core.autocrlf=false clone --depth 1 --branch v1.7.1-beta.3 https://gitlab.com/pokedaisy/pokedaisy.git "$src"
fi
cd "$src"
git submodule update --init --depth 1 third_party/mgba third_party/armgba third_party/rcheevos third_party/zlib
if [ ! -f linux/simple_bar.h ]; then
  git apply --ignore-whitespace "$here/simple-ui.patch"
  # The CMake change is made here, not in the patch: one long line there is easy to damage when a patch is uploaded.
  sed -i -e 's# ../linux/main.c # ../linux/main.c ../linux/simple_list.c #' \
         -e 's#ws2_32 winhttp)#ws2_32 winhttp gdi32 comdlg32 shell32)#' windows/CMakeLists.txt
  grep -q 'simple_list.c' windows/CMakeLists.txt && grep -q 'comdlg32' windows/CMakeLists.txt || { echo "CMake edit failed"; exit 1; }
fi

cmake -G "MinGW Makefiles" -S libretro/armgba -B build/win-gba -DARMGBA_JIT=OFF
cmake --build build/win-gba --target pokedaisy_gba_libretro -j 4
cmake -G "MinGW Makefiles" -S windows -B build/win-host
cmake --build build/win-host -j 4

out="$here/PokeDaisy-simple"
mkdir -p "$out"
cp build/win-host/PokeDaisy.exe "$out/"
cp "$(find build/win-gba -name 'pokedaisy_gba_libretro.dll' | head -n 1)" "$out/"
cp /mingw64/bin/SDL2.dll "$out/"
objcopy --subsystem windows "$out/PokeDaisy.exe"
# the other MinGW files the program and the core need
for f in "$out"/PokeDaisy.exe "$out"/*.dll; do
  ldd "$f" | awk '$3 ~ /^\/mingw64\// {print $3}'
done | sort -u | while read -r dll; do cp "$dll" "$out/"; done
echo
echo "Done. Your program is in: $out"
echo "Copy your game there, rename it to game.gba, then start PokeDaisy.exe."
