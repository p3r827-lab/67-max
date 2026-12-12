#!/usr/bin/env bash
# Builds PokeJohn (the simple-UI emulator) on Windows with all its cores (GB/GBC, GBA, DS). Run it in the "MSYS2 MINGW64" window.
# Needs beside it: simple-ui.patch (UI + DS fix in one), pokejohn.ico
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
if [ "${MSYSTEM:-}" != "MINGW64" ]; then echo "Open 'MSYS2 MINGW64' from the Start menu and run this there."; exit 1; fi
for f in simple-ui.patch pokejohn.ico; do
  [ -f "$here/$f" ] || { echo "Missing $f beside build.sh. Put it there and run again."; exit 1; }
done
pacman -S --needed --noconfirm git unzip mingw-w64-x86_64-{gcc,cmake,make,SDL2,zlib,python}

src="$here/source"
if [ ! -d "$src" ]; then
  git -c core.autocrlf=false clone --depth 1 --branch v1.7.1-beta.3 https://gitlab.com/pokedaisy/pokedaisy.git "$src"
fi
cd "$src"
# mgba: GB / GBC. armgba: GBA. melonds + dsperate-lr: DS. rcheevos: RetroAchievements. zlib: zipped games.
git submodule update --init --depth 1 third_party/mgba third_party/armgba third_party/rcheevos third_party/zlib \
  third_party/melonds third_party/dsperate-lr
if [ ! -f linux/simple_bar.h ]; then
  git apply --ignore-whitespace "$here/simple-ui.patch"   # the whole patch: the UI and the DS fix
elif [ ! -f shared/src/commonMain/cpp/nds/pk_nds_secure.h ]; then
  # an older source folder that already has the UI: take only the DS fix's files from the same patch
  # (DS: a retail dump's encrypted secure area is decrypted for melonDS, FreeBIOS can't, else DS games stay white)
  git apply --ignore-whitespace --include='shared/src/commonMain/cpp/nds/*' "$here/simple-ui.patch"
fi
[ -f shared/src/commonMain/cpp/nds/pk_nds_secure.h ] || { echo "The DS fix did not apply (pk_nds_secure.h is missing). Send me the error above."; exit 1; }
grep -q "pk_nds_secure::decrypt_secure_area" shared/src/commonMain/cpp/nds/pk_nds.cpp || { echo "The DS fix is not in pk_nds.cpp. Send me the error above."; exit 1; }
# The FPS box goes below whichever bar is on top (the window's own, or the game's status bar in fullscreen), and smaller.
sed -i 's|fps_draw(renderer, 6, (bar_fullscreen() ? 0 : bar_height(oh)) + 6, oh, shownFps);|fps_draw(renderer, 6, (barH ? barH : statusH) + 6, oh, shownFps);|' linux/main.c
sed -i 's|const int s = oh / 150 < 2 ? 2 : oh / 150, cell|const int s = oh / 300 < 2 ? 2 : oh / 300, cell|' linux/simple_bar.h
grep -q "barH ? barH : statusH" linux/main.c || { echo "The FPS box fix did not apply to linux/main.c. Send me this line."; exit 1; }
grep -q "oh / 300" linux/simple_bar.h || { echo "The FPS size fix did not apply to linux/simple_bar.h. Send me this line."; exit 1; }

# 3DS (one patch): the built-in Azahar core's host changes (linux/main.c) and the 3DS tab + labels (linux/library.c).
if [ -f "$here/3ds.patch" ]; then
  if grep -q "coreIsCitra" linux/main.c; then
    echo "3ds.patch: already applied."
  else
    git apply --ignore-whitespace "$here/3ds.patch" || { echo "3ds.patch did not apply. Send me the error above."; exit 1; }
  fi
  grep -q "coreIsCitra" linux/main.c && grep -q "V_3DS" linux/library.c || { echo "The 3DS patch is not in the source. Send me this line."; exit 1; }
else
  echo "3ds.patch is not beside build.sh: building without 3DS."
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

# DS core (melonDS): the biggest build. The JIT is turned off (-DPD_DS_JIT=OFF) so DS games run on the interpreter by default:
# with the JIT on, a DS game opens to a white window. If the build fails, GB / GBC / GBA still work.
grep -rqs "PD_DS_JIT" windows shared libretro || { echo "PD_DS_JIT is not in the source: the JIT flag does nothing. Send me this message."; exit 1; }
dsOk=1
if cmake -G "MinGW Makefiles" -S windows/ds-core -B build/win-ds -DPD_DS_JIT=OFF && cmake --build build/win-ds --target pokedaisy_ds_libretro -j 2; then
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
# 3DS core (Azahar): kept in the repo (core/azahar_libretro.dll, or the release zip in core/); only if neither is there is it downloaded. Never stops the build.
# It is copied after the ldd loop above: it only needs Windows' own DLLs.
if [ -f "$here/3ds.patch" ]; then
  tmp3="$here/core-tmp"; rm -rf "$tmp3"; mkdir -p "$tmp3"
  if [ -f "$here/core/azahar_libretro.dll" ]; then
    cp "$here/core/azahar_libretro.dll" "$out/" && echo "3DS core added from the repo: azahar_libretro.dll"
  else
    for z in "$here"/core/*.zip; do
      [ -f "$z" ] || continue
      if unzip -oq "$z" -d "$tmp3" && [ -n "$(find "$tmp3" -name azahar_libretro.dll | head -n 1)" ]; then
        cp "$(find "$tmp3" -name azahar_libretro.dll | head -n 1)" "$out/" && echo "3DS core added from the repo: $(basename "$z")"
        break
      fi
    done
  fi
  if [ ! -f "$out/azahar_libretro.dll" ]; then
    echo "No 3DS core in the repo: downloading Azahar's."
    if curl -fsSL -o "$tmp3/az.zip" "https://github.com/azahar-emu/azahar/releases/download/2127.1/azahar-libretro-windows-x86_64-2127.1.zip" \
       && unzip -oq "$tmp3/az.zip" -d "$tmp3" && [ -f "$tmp3/azahar_libretro.dll" ]; then
      cp "$tmp3/azahar_libretro.dll" "$out/" && echo "3DS core added (downloaded): azahar_libretro.dll"
    else
      echo "WARNING: could not get a 3DS core. 3DS games will not show. Send me this line."
    fi
  fi
  rm -rf "$tmp3"
fi
echo
echo "Done. Your program is in: $out"
echo "Put your games (.gba .gbc .gb .nds, or zips of them) in the roms folder beside PokeJohn.exe, or copy one as game.gba."
echo "Cores built: GB/GBC, GBA$([ "$dsOk" = 1 ] && echo ', DS')"
if [ -f "$out/azahar_libretro.dll" ]; then echo "3DS core: in the build."; else echo "3DS core: NOT in the build (3DS games will not show)."; fi
echo "DS check: run PokeJohn.exe 2> log.txt with a DS game; log.txt should say 'secure area: was encrypted' (or nothing if the game was already decrypted)."
