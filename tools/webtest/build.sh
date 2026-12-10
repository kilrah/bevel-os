#!/usr/bin/env bash
# Build tools/webtest (the page engine on a Windows PC) into build/webtest/webtest.exe with mingw-w64 gcc.
# QuickJS is compiled once into build/webtest/qjs. Needs curl on the PATH to run.
cd "$(dirname "$0")/../.." || exit 1
OUT=build/webtest
mkdir -p "$OUT/qjs"
for q in quickjs cutils dtoa libregexp libunicode; do
  if [ ! -f "$OUT/qjs/$q.o" ] || [ "third_party/quickjs/$q.c" -nt "$OUT/qjs/$q.o" ]; then
    gcc -O1 -w '-DCONFIG_VERSION="2026-06-04"' -c "third_party/quickjs/$q.c" -o "$OUT/qjs/$q.o" || exit 1
  fi
done
gcc -static -O1 -g -Wall -Wno-unused-function -Wno-format-truncation -DWEB_ENGINE=1 -Iapps/web -Ithird_party/stb \
    -Ithird_party/quickjs tools/webtest/webtest.c tools/webtest/bench.c apps/web/*.c "$OUT"/qjs/*.o \
    -o "$OUT/webtest.exe" -lm -lpthread && echo "$OUT/webtest.exe"
