#!/usr/bin/env bash
# Build every apps/<Name>.c into disk/Apps/<target>/<Name>.elf (a position-independent ELF for the
# loader). An app needs nothing but apps/bevel.h (Player.c also third_party/minimp3). On the P4 the page
# engine (apps/web, with third_party/stb and QuickJS) is built once, as the library Web.lib, which the
# Browser and WLED load (apps/web/web_lib.h); the firmware puts it in /System. Run from a shell where
# ESP-IDF is active, so the toolchain is on the PATH; the target only picks the compiler.
#   tools/build_apps.sh            -> esp32p4 (RISC-V, the JC1060P470-V2 board)
#   tools/build_apps.sh esp32s3    -> the ESP32-S3 VGA devkit (Xtensa)
TARGET=${1:-esp32p4}
cd "$(dirname "$0")/.." || exit 1
case "$TARGET" in
  esp32p4)
    CC=riscv32-esp-elf-gcc
    STRIP=riscv32-esp-elf-strip
    ARCH="-march=rv32imafc_zicsr_zifencei -mabi=ilp32f"
    EXTRA="--remove-section=.riscv.attributes"
    DEFINES="-DBV_ARCH_RISCV=1"
    LIBS=""      # no libgcc: the RISC-V one is not position-independent; the OS exports those routines
    ;;
  esp32s3)
    CC=xtensa-esp32s3-elf-gcc
    STRIP=xtensa-esp32s3-elf-strip
    ARCH="-mlongcalls"
    EXTRA="--remove-section=.xt.lit --remove-section=.xt.prop --remove-section=.xtensa.info"
    DEFINES="-DBV_ARCH_RISCV=0"
    LIBS="-lgcc"
    ;;
  *) echo "target must be esp32p4 or esp32s3"; exit 1 ;;
esac
OUT=disk/Apps/$TARGET
mkdir -p "$OUT"
# The page engine library (P4). QuickJS is compiled on its own (its own warnings, and it changes rarely)
# into build/apps-qjs, with -Os: at -O2 it is 190 KB bigger, and the firmware carries the library (it
# would leave the P4's 4 MB app partition almost full). Layout and painting want -O2.
WEBINC="-Iapps/web -Ithird_party/stb -Ithird_party/quickjs"
if [ "$TARGET" = "esp32p4" ]; then
  QJS=build/apps-qjs
  mkdir -p "$QJS"
  QOBJS=""
  for q in quickjs cutils dtoa libregexp libunicode; do
    if [ ! -f "$QJS/$q.o" ] || [ "third_party/quickjs/$q.c" -nt "$QJS/$q.o" ]; then
      $CC $ARCH -Os -fPIC -fdata-sections -ffunction-sections -fvisibility=hidden $DEFINES -DBEVEL_OS=1 \
          '-DCONFIG_VERSION="2026-06-04"' -w -Wno-incompatible-pointer-types -c "third_party/quickjs/$q.c" -o "$QJS/$q.o" || exit 1
    fi
    QOBJS="$QOBJS $QJS/$q.o"
  done
  $CC $ARCH -O2 -Wall -Wno-unused-function -Wno-format-truncation -fPIC -shared -nostartfiles -nostdlib -e web_lib_entry \
      $DEFINES -DBEVEL_OS=1 $WEBINC -Iapps -fdata-sections -ffunction-sections -Wl,--gc-sections -fvisibility=hidden \
      -Wl,--strip-all -Wl,--strip-debug apps/web/*.c apps/web/bevel/lib.c apps/web/bevel/view.c $QOBJS -o "$OUT/Web.lib" || exit 1
  $STRIP --strip-unneeded --remove-section=.comment --remove-section=.dynamic $EXTRA "$OUT/Web.lib"
  printf "%-14s %6d bytes\n" "Web.lib" "$(wc -c < "$OUT/Web.lib")"
fi
for src in apps/*.c; do
  name=$(basename "$src" .c)
  [ "$name" = "crt" ] && continue
  # the S3 board has no sound output (and its libgcc's 64-bit division cannot go into a shared ELF)
  if [ "$name" = "Player" ] && [ "$TARGET" = "esp32s3" ]; then echo "Player.elf     skipped: no sound on this board"; continue; fi
  out="$OUT/$name.elf"
  # the music player decodes MP3 (third_party/minimp3), which wants speed more than size
  case "$name" in
    Player) FLAGS="-O2 -Ithird_party/minimp3 -Wno-format-truncation" ;;
    Browser) FLAGS="-Wno-format-truncation" ;;
    *) FLAGS="" ;;
  esac
  # the P4's browser uses the page engine library (the stubs in client.c call it)
  MORE=""
  if [ "$name" = "Browser" ] && [ "$TARGET" = "esp32p4" ]; then
    FLAGS="$FLAGS -DWEB_ENGINE=1 $WEBINC"
    MORE="apps/web/bevel/client.c"
  fi
  $CC $ARCH -Os $FLAGS -Wall -fPIC -shared -nostartfiles -nostdlib -e bevel_entry $DEFINES \
      -fdata-sections -ffunction-sections -Wl,--gc-sections -fvisibility=hidden \
      -Wl,--strip-all -Wl,--strip-debug -Iapps apps/crt.c "$src" $MORE $LIBS -o "$out" || exit 1
  $STRIP --strip-unneeded --remove-section=.comment --remove-section=.dynamic $EXTRA "$out"
  printf "%-14s %6d bytes\n" "$name.elf" "$(wc -c < "$out")"
done
