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
  # 3DS looks, edited in by text (no extra file): (1) the library's picture of a 3DS game is the last frame of its top screen, taken
  # from the frame the host already holds in memory (no top bar, menu or background in it; a black loading frame is not kept);
  # (2) the empty space around a 3DS game's picture is filled with a dimmed, enlarged copy of the game's own top screen.
  # Every place is checked first and nothing is written unless all are found, so a miss only prints a warning.
  python - <<'PYEOF' || echo "WARNING: the 3DS last-frame cover / background step did not apply. The build goes on without it. Send me the message above."
import sys
P = "linux/main.c"
with open(P, encoding="utf-8", newline="") as f:
    raw = f.read()
crlf = "\r\n" in raw
t = raw.replace("\r\n", "\n")
if "cover_grab_3ds" in t:
    print("3DS last-frame cover and background: already in.")
    sys.exit(0)

def once(text, old, new, what):
    n = text.count(old)
    if n != 1:
        sys.exit("3DS looks: cannot find the place for '%s' (found %d times)." % (what, n))
    return text.replace(old, new)

GRAB = r"""/* A 3DS game's cover: the top screen of the last frame the core drew, read from the frame this host already holds in memory
 * (glFlipped), so no top bar, menu or background is in it. The stacked frame (top over bottom, 400n x 480n) is cut to its top
 * screen, any other layout's frame is taken whole. Area-averaged into the square the list draws 3:2 (fitted, not stretched). A black frame (a loading
 * moment) is not kept: the cover stays the last good one. */
static void cover_grab_3ds(void) {
  const int w = hwFrameW, h = hwFrameH;
  if (!hwOn || !glFlipped || w < 64 || h < 64)
    return;
  const int n = w / 400;
  const int sw = w, sh = (n >= 1 && w == 400 * n && h == 480 * n) ? 240 * n : h;
  static uint32_t tmp[COVER_S * COVER_S];
  unsigned long long sum = 0;
  // The list shows the square as 3:2: the screen is fitted into that shape, its own proportions (black bars above and below
  // a 400x240 top screen), so it is not stretched.
  const double aspect = (double)sw / (double)sh;
  const double fw = aspect <= 1.5 ? aspect / 1.5 : 1.0, fh = aspect <= 1.5 ? 1.0 : 1.5 / aspect;
  for (int y = 0; y < COVER_S; y++) {
    const double v0 = ((double)y / COVER_S - 0.5) / fh + 0.5, v1 = ((double)(y + 1) / COVER_S - 0.5) / fh + 0.5;
    int y0 = v0 <= 0 ? 0 : (int)(v0 * sh), y1 = v1 >= 1 ? sh : (int)(v1 * sh);
    if (y1 <= y0)
      y1 = y0 + 1;
    for (int x = 0; x < COVER_S; x++) {
      const double u0 = ((double)x / COVER_S - 0.5) / fw + 0.5, u1 = ((double)(x + 1) / COVER_S - 0.5) / fw + 0.5;
      if (v1 <= 0 || v0 >= 1 || u1 <= 0 || u0 >= 1) {
        tmp[y * COVER_S + x] = 0; // a bar
        continue;
      }
      int x0 = u0 <= 0 ? 0 : (int)(u0 * sw), x1 = u1 >= 1 ? sw : (int)(u1 * sw);
      if (x1 <= x0)
        x1 = x0 + 1;
      unsigned long r = 0, g = 0, b = 0, cnt = 0;
      for (int sy = y0; sy < y1 && sy < h; sy++)
        for (int sx = x0; sx < x1 && sx < w; sx++) {
          const unsigned char *p = glFlipped + ((size_t)sy * w + sx) * 4; // R, G, B, A
          r += p[0], g += p[1], b += p[2], cnt++;
        }
      if (!cnt)
        cnt = 1;
      const unsigned long rr = r / cnt, gg = g / cnt, bb = b / cnt;
      tmp[y * COVER_S + x] = (uint32_t)(rr << 16 | gg << 8 | bb);
      sum += rr + gg + bb;
    }
  }
  if (sum / ((unsigned long long)COVER_S * COVER_S * 3) < 6)
    return;
  memcpy(coverSnap, tmp, sizeof tmp);
  coverHave = true;
}
"""
BACK = r"""/* 3DS: the empty space around the picture (the window's shape is not the game's) is filled with a dimmed, enlarged copy of the
 * game's own top screen. Drawn first; the picture itself goes over it. */
static void citra_backdrop(int ow, int oh, int barH) {
  if (!coreIsCitra || !frameTexture || frameW < 64 || frameH < 64 || oh - barH < 1)
    return;
  const int n = frameW / 400;
  const bool stacked = n >= 1 && frameW == 400 * n && frameH == 480 * n;
  const SDL_Rect src = {0, 0, frameW, stacked ? 240 * n : frameH};
  const SDL_Rect all = {0, barH, ow, oh - barH};
  SDL_RenderCopy(renderer, frameTexture, &src, &all);
  SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(renderer, 0, 0, 0, 190);
  SDL_RenderFillRect(renderer, &all);
  SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
  SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
}
"""
t = once(t, "static size_t glPixelsSize;\n",
         "static size_t glPixelsSize;\nstatic int hwFrameW, hwFrameH; // the size of the frame glFlipped holds\n", "the frame size variables")
t = once(t, "  SDL_Rect r = {0, 0, w, h};\n  SDL_UpdateTexture(frameTexture, &r, glFlipped, w * 4);\n}",
         "  hwFrameW = w;\n  hwFrameH = h;\n  SDL_Rect r = {0, 0, w, h};\n  SDL_UpdateTexture(frameTexture, &r, glFlipped, w * 4);\n}", "hw_frame")
t = once(t, "static void cover_grab(void) {\n",
         GRAB + "static void cover_grab(void) {\n  if (coreIsCitra) {\n    cover_grab_3ds();\n    return;\n  }\n", "cover_grab")
t = once(t, "static void present_game(const struct pd_menu *menu) {\n",
         BACK + "static void present_game(const struct pd_menu *menu) {\n", "present_game")
t = once(t, "  if (!filteredFrame && frameTexture && frameW > 0 && !citra_custom_draw(ow, oh, barH)) {\n",
         "  if (!filteredFrame && coreIsCitra && hwOn)\n    citra_backdrop(ow, oh, barH);\n"
         "  if (!filteredFrame && frameTexture && frameW > 0 && !citra_custom_draw(ow, oh, barH)) {\n", "the frame's draw")
with open(P, "w", encoding="utf-8", newline="") as f:
    f.write(t.replace("\n", "\r\n") if crlf else t)
print("3DS last-frame cover and background: added.")
PYEOF
else
  echo "3ds.patch is not beside build.sh: building without 3DS."
fi

# Custom game backgrounds, edited in by text (no extra file): the game's right-click menu in the list gets SET BACKGROUND (a PNG or JPG,
# picked with Windows' file dialog) and REMOVE BACKGROUND; the game then draws that picture behind its own picture, over the
# window's empty space. The picture is kept in DATA/backgrounds/<game file>.png or .jpg. Nothing is written unless every place is found.
# JPG backgrounds use stb_image.h (public-domain image decoder), which 3ds.patch puts in linux/. If it is missing, PNG backgrounds still work.
[ -f linux/stb_image.h ] || echo "WARNING: linux/stb_image.h is missing (3ds.patch did not bring it): backgrounds will be PNG only."
python - <<'PYEOF2' || echo "WARNING: the custom background step did not apply. The build goes on without it. Send me the message above."
import sys, os

def load(p):
    with open(p, encoding="utf-8", newline="") as f:
        raw = f.read()
    return raw.replace("\r\n", "\n"), "\r\n" in raw

def save(p, t, crlf):
    with open(p, "w", encoding="utf-8", newline="") as f:
        f.write(t.replace("\n", "\r\n") if crlf else t)

def once(text, old, new, what):
    n = text.count(old)
    if n != 1:
        sys.exit("custom background: cannot find the place for '%s' (found %d times)." % (what, n))
    return text.replace(old, new)

FILES = ["linux/cover_png.c", "linux/cover_png.h", "linux/library.h", "linux/library.c", "linux/main.c"]
T = {}
for p in FILES:
    T[p] = load(p)
if "bg_draw(" in T["linux/main.c"][0]:
    print("custom background: already in.")
    sys.exit(0)

# ---- cover_png: the whole picture, as it is (the decoder is the cover art's own)
t, c = T["linux/cover_png.h"]
t = once(t, "bool cover_png_square(const char *path, int size, uint32_t *out, bool fit);\n",
         "bool cover_png_square(const char *path, int size, uint32_t *out, bool fit);\n\n"
         "/* [path]'s whole picture (0xAARRGGBB, malloc'd: free it) and its size; NULL = not a PNG/JPG this reads. */\n"
         "uint32_t *cover_png_full(const char *path, int *w, int *h);\n", "cover_png.h")
T["linux/cover_png.h"] = (t, c)
t, c = T["linux/cover_png.c"]
if "static uint32_t *decode(" not in t:
    sys.exit("custom background: cover_png.c has no decode().")
JPG = os.path.exists("linux/stb_image.h")
JPGC = r"""
/* A picture the player picked: a PNG the cover art's own decoder reads, else (stb_image) a JPEG or any other PNG. A picture
 * wider or taller than 2560 pixels is averaged down, so a phone photo does not become a huge texture. */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "stb_image.h"
uint32_t *cover_png_full(const char *path, int *w, int *h) {
  uint32_t *px = decode(path, w, h);
  if (px)
    return px;
  int iw = 0, ih = 0, comp = 0;
  unsigned char *src = stbi_load(path, &iw, &ih, &comp, 4);
  if (!src)
    return NULL;
  if (iw < 1 || ih < 1 || iw > 16384 || ih > 16384) {
    stbi_image_free(src);
    return NULL;
  }
  int k = 1;
  while (iw / k > 2560 || ih / k > 2560)
    k++;
  const int ow = iw / k, oh = ih / k;
  uint32_t *out = malloc((size_t)ow * (size_t)oh * 4);
  if (!out) {
    stbi_image_free(src);
    return NULL;
  }
  for (int y = 0; y < oh; y++)
    for (int x = 0; x < ow; x++) {
      unsigned long r = 0, g = 0, b = 0, a = 0;
      for (int dy = 0; dy < k; dy++)
        for (int dx = 0; dx < k; dx++) {
          const unsigned char *q = src + ((size_t)(y * k + dy) * (size_t)iw + (size_t)(x * k + dx)) * 4;
          r += q[0], g += q[1], b += q[2], a += q[3];
        }
      const unsigned long n = (unsigned long)k * (unsigned long)k;
      out[(size_t)y * (size_t)ow + (size_t)x] = (uint32_t)((a / n) << 24 | (r / n) << 16 | (g / n) << 8 | (b / n));
    }
  stbi_image_free(src);
  *w = ow;
  *h = oh;
  return out;
}
"""
if JPG:
    t = t.rstrip("\n") + "\n" + JPGC
else:
    t = t.rstrip("\n") + "\n\nuint32_t *cover_png_full(const char *path, int *w, int *h) { return decode(path, w, h); }\n"
T["linux/cover_png.c"] = (t, c)

# ---- library.h: the host's picture dialog
t, c = T["linux/library.h"]
t = once(t, "  const char *(*pickSave)(const char *title);\n  const char *version;\n};",
         "  const char *(*pickSave)(const char *title);\n  const char *version;\n"
         "  /* A picture (PNG) for SET BACKGROUND, by native file dialog; NULL when cancelled or no dialog is available. */\n"
         "  const char *(*pickImage)(const char *title);\n};", "struct lib_host")
T["linux/library.h"] = (t, c)

# ---- library.c: two rows in the game's menu
LIB = r"""/* SET BACKGROUND: a picture (PNG or JPG) the player picks is kept as DATA/backgrounds/<game file>.png or .jpg, and the game
 * draws it behind its picture (the window's empty space) every time it runs. REMOVE BACKGROUND deletes it. */
static void bg_path(const struct game *g, const char *ext, char *out, size_t n) {
  const char *dot = strrchr(g->file, '.');
  snprintf(out, n, "%s/backgrounds/%.*s.%s", dataDir, (int)(dot ? dot - g->file : (long)strlen(g->file)), g->file, ext);
}
static bool bg_is_jpeg_name(const char *p) {
  const char *d = strrchr(p, '.');
  if (!d)
    return false;
  char e[8];
  size_t i = 0;
  for (d++; *d && i < sizeof e - 1; d++, i++)
    e[i] = (*d >= 'A' && *d <= 'Z') ? (char)(*d + 32) : *d;
  e[i] = 0;
  return !strcmp(e, "jpg") || !strcmp(e, "jpeg");
}
static void bg_pick(const struct game *g) {
  if (!host || !host->pickImage) {
    say("No file dialog on this system");
    return;
  }
  const char *src = host->pickImage("SET BACKGROUND (PNG or JPG)");
  if (!src || !*src)
    return;
  int w = 0, h = 0;
  uint32_t *px = cover_png_full(src, &w, &h); // only a picture the game can draw is kept
  if (!px) {
    say("Not a picture this reads (PNG or JPG)");
    return;
  }
  free(px);
  const bool jpg = bg_is_jpeg_name(src);
  char dir[PATH_MAX + 16], dst[PATH_MAX + 32], other[PATH_MAX + 32], tmp[PATH_MAX + 40];
  snprintf(dir, sizeof dir, "%s/backgrounds", dataDir);
  pd_mkdir(dir);
  bg_path(g, jpg ? "jpg" : "png", dst, sizeof dst);
  bg_path(g, jpg ? "png" : "jpg", other, sizeof other);
  snprintf(tmp, sizeof tmp, "%s.new", dst);
  FILE *in = fopen(src, "rb"), *out = fopen(tmp, "wb");
  bool ok = in && out;
  char buf[65536];
  size_t got;
  while (ok && (got = fread(buf, 1, sizeof buf, in)) > 0)
    ok = fwrite(buf, 1, got, out) == got;
  if (in)
    fclose(in);
  if (out && fclose(out) != 0)
    ok = false;
  if (ok) {
    remove(other); // a game has one background: the old one (the other kind) goes
    remove(dst);
    ok = rename(tmp, dst) == 0;
  }
  if (!ok)
    remove(tmp);
  say(ok ? "Background set" : "Couldn't save the background");
}
static void bg_remove(const struct game *g) {
  char a[PATH_MAX + 32], b[PATH_MAX + 32];
  bg_path(g, "png", a, sizeof a);
  bg_path(g, "jpg", b, sizeof b);
  const bool gone = (remove(a) == 0) | (remove(b) == 0);
  say(gone ? "Background removed" : "This game has no background");
}

"""
t, c = T["linux/library.c"]
t = once(t, "static int menu_rows(void) { return desktop_entries() ? 8 : 7; }",
         "static int menu_rows(void) { return desktop_entries() ? 10 : 9; }", "menu_rows")
t = once(t,
         '    const char *rows[8] = {"PLAY", g->fav ? "UNFAVORITE" : "FAVORITE", "CHEATS", "IMPORT SAVE", "INFO",\n'
         '                           "HIDE", "ADD TO DESKTOP", "CANCEL"};\n'
         '    if (rowsN == 7)\n'
         '      rows[6] = "CANCEL";\n',
         '    const char *rows[10] = {"PLAY", g->fav ? "UNFAVORITE" : "FAVORITE", "CHEATS", "IMPORT SAVE", "INFO",\n'
         '                            "HIDE", "SET BACKGROUND", "REMOVE BACKGROUND", "ADD TO DESKTOP", "CANCEL"};\n'
         '    if (rowsN == 9)\n'
         '      rows[8] = "CANCEL";\n', "the game menu's rows")
t = once(t, "  case 6:\n    if (desktop)\n      desktop_entry(g);\n    break;\n",
         "  case 6:\n    bg_pick(g);\n    break;\n"
         "  case 7:\n    bg_remove(g);\n    break;\n"
         "  case 8:\n    if (desktop)\n      desktop_entry(g);\n    break;\n", "menu_choose")
t = once(t, "static void menu_choose(void) {\n", LIB + "static void menu_choose(void) {\n", "the background functions")
T["linux/library.c"] = (t, c)

# ---- main.c: the file dialog, loading, drawing
PICK = ("#ifdef _WIN32\n"
        "/* SET BACKGROUND (the game's menu in the list): Windows' own open dialog, filtered to PNG and JPG pictures. */\n"
        "static const char *pick_image_file(const char *title) {\n"
        "  static char out[PATH_MAX];\n"
        "  char file[PATH_MAX] = \"\";\n"
        "  OPENFILENAMEA ofn;\n"
        "  memset(&ofn, 0, sizeof ofn);\n"
        "  ofn.lStructSize = sizeof ofn;\n"
        "  ofn.lpstrFile = file;\n"
        "  ofn.nMaxFile = (DWORD)sizeof file;\n"
        "  ofn.lpstrTitle = title;\n"
        "  ofn.lpstrFilter = \"Pictures (*.png;*.jpg;*.jpeg)\\0*.png;*.jpg;*.jpeg\\0All files (*.*)\\0*.*\\0\\0\";\n"
        "  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;\n"
        "  if (!GetOpenFileNameA(&ofn))\n"
        "    return NULL;\n"
        "  snprintf(out, sizeof out, \"%s\", file);\n"
        "  return out;\n"
        "}\n"
        "#else\n"
        "#define pick_image_file NULL\n"
        "#endif\n")
BG = r"""/* A game's own background picture (SET BACKGROUND in the list's game menu): DATA/backgrounds/<game file>.png or .jpg, drawn over the
 * window's empty space behind the game's picture, cropped to fill it. Loaded when the game starts, dropped when it ends. */
static SDL_Texture *bgTexture;
static int bgW, bgH;
static void bg_unload(void) {
  if (bgTexture)
    SDL_DestroyTexture(bgTexture);
  bgTexture = NULL;
}
static void bg_load(const char *path) {
  bg_unload();
  if (!path || !renderer)
    return;
  const char *file = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
  const char *back = strrchr(file, '\\');
  if (back)
    file = back + 1;
  const char *dot = strrchr(file, '.');
  char bg[PATH_MAX * 2 + 32];
  int w = 0, h = 0;
  uint32_t *px = NULL;
  static const char *const exts[] = {"png", "jpg"};
  for (int e = 0; e < 2 && !px; e++) {
    snprintf(bg, sizeof bg, "%s/backgrounds/%.*s.%s", root, (int)(dot ? dot - file : (long)strlen(file)), file, exts[e]);
    px = cover_png_full(bg, &w, &h);
  }
  if (!px)
    return;
  SDL_Texture *tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
  if (tex && SDL_UpdateTexture(tex, NULL, px, w * 4) == 0) {
    SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
    bgTexture = tex;
    bgW = w;
    bgH = h;
  } else if (tex) {
    SDL_DestroyTexture(tex);
  }
  free(px);
}
static void bg_draw(int ow, int oh, int barH) {
  if (!bgTexture || bgW < 1 || bgH < 1 || oh - barH < 1)
    return;
  const SDL_Rect all = {0, barH, ow, oh - barH};
  SDL_Rect src = {0, 0, bgW, bgH};
  if ((long)bgW * all.h > (long)bgH * all.w) { // wider than the window: cut the sides
    src.w = (int)((long)bgH * all.w / all.h);
    src.x = (bgW - src.w) / 2;
  } else { // taller: cut the top and bottom
    src.h = (int)((long)bgW * all.h / all.w);
    src.y = (bgH - src.h) / 2;
  }
  if (src.w < 1)
    src.w = 1;
  if (src.h < 1)
    src.h = 1;
  SDL_RenderCopy(renderer, bgTexture, &src, &all);
}
"""
t, c = T["linux/main.c"]
t = once(t, '#include "simple_bar.h"\n', '#include "simple_bar.h"\n#include "cover_png.h"\n', "the include")
t = once(t, "static void present_game(const struct pd_menu *menu) {\n", BG + "static void present_game(const struct pd_menu *menu) {\n", "present_game")
if t.count("!citra_custom_draw(ow, oh, barH)) {\n") == 1:
    line = "  if (!filteredFrame && frameTexture && frameW > 0 && !citra_custom_draw(ow, oh, barH)) {\n"
else:
    line = "  if (!filteredFrame && frameTexture && frameW > 0) {\n"
t = once(t, line, "  if (!filteredFrame && bgTexture)\n    bg_draw(ow, oh, barH);\n" + line, "the frame's draw")
t = once(t, "  coverHave = coverGrab = false; // this game's own frames only\n",
         "  coverHave = coverGrab = false; // this game's own frames only\n  bg_load(path);\n", "run_game's start")
t = once(t, "    cover_write(romPath); // the last frame replaces the game's old cover\n",
         "    cover_write(romPath); // the last frame replaces the game's old cover\n  bg_unload();\n", "run_game's end")
t = once(t, "static bool libraryController; // its CONTROLLER row was picked: the loop opens that page\n",
         "static bool libraryController; // its CONTROLLER row was picked: the loop opens that page\n" + PICK, "the picture dialog")
t = once(t, "lib_step, pick_save_file,\n                                      PD_DESKTOP_VERSION};",
         "lib_step, pick_save_file,\n                                      PD_DESKTOP_VERSION, pick_image_file};", "libraryHost")
T["linux/main.c"] = (t, c)

for p in FILES:
    save(p, *T[p])
print("custom background: added.")
PYEOF2

# the program's icon (exe, taskbar, title bar): pokejohn.ico from beside this script
cp "$here/pokejohn.ico" windows/pokedaisy.ico

# GB / GBC core (mGBA)
# Nintendo Switch (Pokemon only, through Eden): switch.patch adds the SWITCH tab and the launcher. It goes on after every
# other source edit (it was made against that result). A miss only drops Switch; the rest of the build goes on.
switchOk=0
if [ -f "$here/switch.patch" ]; then
  if [ -f linux/switch_eden.h ]; then
    echo "switch.patch: already applied."; switchOk=1
  elif git apply --ignore-whitespace -C1 "$here/switch.patch"; then
    switchOk=1
  else
    echo "WARNING: switch.patch did not apply: building without Switch. Send me the message above."
  fi
fi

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
if [ -f "$here/sprites.pjs" ]; then cp "$here/sprites.pjs" "$out/" && echo "3DS companion pictures added: sprites.pjs"; else echo "NOTE: no sprites.pjs in the repo: the 3DS companion has no Pokemon pictures"; fi
if [ -f "$here/types.pjs" ]; then cp "$here/types.pjs" "$out/" && echo "3DS companion type badges added: types.pjs"; else echo "NOTE: no types.pjs in the repo: the 3DS companion has no type badges"; fi
if [ -f "$here/chips3.pjs" ]; then cp "$here/chips3.pjs" "$out/" && echo "3DS companion Generation III type chips added: chips3.pjs"; fi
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
# Switch core (the Eden embed DLL), kept in the repo as core/eden_embed.zip (or core/eden_embed.dll).
if [ "$switchOk" = 1 ]; then
  tmpNsw="$(mktemp -d)"
  if [ -f "$here/core/eden_embed.dll" ]; then
    cp "$here/core/eden_embed.dll" "$out/"
  elif [ -f "$here/core/eden_embed.zip" ]; then
    unzip -oq "$here/core/eden_embed.zip" -d "$tmpNsw" || true
    find "$tmpNsw" -name eden_embed.dll -exec cp {} "$out/" \;
    find "$tmpNsw" -name 'LICENSE*' -exec cp {} "$out/eden-LICENSE.txt" \;
  fi
  rm -rf "$tmpNsw"
fi
echo
echo "Done. Your program is in: $out"
echo "Put your games (.gba .gbc .gb .nds, or zips of them) in the roms folder beside PokeJohn.exe, or copy one as game.gba."
echo "Cores built: GB/GBC, GBA$([ "$dsOk" = 1 ] && echo ', DS')"
if [ -f "$out/azahar_libretro.dll" ]; then echo "3DS core: in the build."; else echo "3DS core: NOT in the build (3DS games will not show)."; fi
if [ -f "$out/eden_embed.dll" ]; then echo "Switch core: in the build."; else echo "Switch core: NOT in the build (Switch games will not show)."; fi
echo "DS check: run PokeJohn.exe 2> log.txt with a DS game; log.txt should say 'secure area: was encrypted' (or nothing if the game was already decrypted)."
