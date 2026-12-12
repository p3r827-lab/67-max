#!/usr/bin/env bash
# Builds PokeJohn (the simple-UI emulator) on Windows with all its cores (GB/GBC, GBA, DS). Run it in the "MSYS2 MINGW64" window.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
if [ "${MSYSTEM:-}" != "MINGW64" ]; then echo "Open 'MSYS2 MINGW64' from the Start menu and run this there."; exit 1; fi

pacman -S --needed --noconfirm git mingw-w64-x86_64-{gcc,cmake,make,SDL2,zlib,python}

src="$here/source"
if [ ! -d "$src" ]; then
  git -c core.autocrlf=false clone --depth 1 --branch v1.7.1-beta.3 https://gitlab.com/pokedaisy/pokedaisy.git "$src"
fi
cd "$src"
# mgba: GB / GBC. armgba: GBA. melonds + dsperate-lr: DS. rcheevos: RetroAchievements. zlib: zipped games.
git submodule update --init --depth 1 third_party/mgba third_party/armgba third_party/rcheevos third_party/zlib \
    third_party/melonds third_party/dsperate-lr
if [ ! -f linux/simple_bar.h ]; then
  git apply --ignore-whitespace "$here/simple-ui.patch"
fi

# the program's icon (exe, taskbar, title bar): pokejohn.ico from beside this script
cp "$here/pokejohn.ico" windows/pokedaisy.ico

# GB / GBC core (mGBA)
cmake -G "MinGW Makefiles" -S libretro -B build/win-gbc
cmake --build build/win-gbc --target pokedaisy_gbc_libretro -j 4
# GBA core (armGBA, interpreter: its recompiler crashes on Windows)
cmake -G "MinGW Makefiles" -S libretro/armgba -B build/win-gba -DARMGBA_JIT=OFF
cmake --build build/win-gba --target pokedaisy_gba_libretro -j 4
# the program
cmake -G "MinGW Makefiles" -S windows -B build/win-host
cmake --build build/win-host -j 4
# DS core (melonDS): the biggest build. If it fails, GB / GBC / GBA still work.
dsOk=1
if cmake -G "MinGW Makefiles" -S windows/ds-core -B build/win-ds && cmake --build build/win-ds --target pokedaisy_ds_libretro -j 2; then
  :
else
  dsOk=0
  echo "WARNING: the DS core did not build. DS games will not open. Send me the error above."
fi

out="$here/PokeJohn"
mkdir -p "$out"
cp build/win-host/PokeDaisy.exe "$out/PokeJohn.exe"
cp "$(find build/win-gbc -name 'pokedaisy_gbc_libretro.dll' | head -n 1)" "$out/"
cp "$(find build/win-gba -name 'pokedaisy_gba_libretro.dll' | head -n 1)" "$out/"
if [ "$dsOk" = 1 ]; then cp "$(find build/win-ds -name 'pokedaisy_ds_libretro.dll' | head -n 1)" "$out/"; fi
cp /mingw64/bin/SDL2.dll "$out/"
objcopy --subsystem windows "$out/PokeJohn.exe"
# the other MinGW files the program and the cores need
for f in "$out"/PokeJohn.exe "$out"/*.dll; do
  ldd "$f" | awk '$3 ~ /^\/mingw64\// {print $3}'
done | sort -u | while read -r dll; do cp "$dll" "$out/"; done
echo
echo "Done. Your program is in: $out"
echo "Put your games (.gba .gbc .gb .nds, or zips of them) in the roms folder beside PokeJohn.exe, or copy one as game.gba."
echo "Cores built: GB/GBC, GBA$([ "$dsOk" = 1 ] && echo ', DS')"
