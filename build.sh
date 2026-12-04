#!/bin/sh
# Builds Fireteam on Linux with MinGW-w64 and runs the tests.
#   ./build.sh          tests, steam_api64.dll, the installer, checksums
#   ./build.sh tests    tests only
# Output goes to build/. Needs: gcc, x86_64-w64-mingw32-gcc and -windres.
# Get MinHook first: git submodule update --init
set -e
cd "$(dirname "$0")"
VER=$(sed -n 's/#define FIRETEAM_VERSION "\(.*\)"/\1/p' src/fireteam.c)
MH=third_party/minhook
mkdir -p build

echo "== tests"
F="-O1 -g -Wall -Wno-unused-function -Wno-missing-field-initializers -Wno-unused-variable"
gcc $F -o build/test_relay      test/test_relay.c      src/relay.c src/charges.c
gcc $F -o build/test_plan       test/test_plan.c       src/relay.c src/charges.c
gcc $F -o build/test_map_owners test/test_map_owners.c src/relay.c src/charges.c
gcc $F -o build/test_charges    test/test_charges.c    src/charges.c
gcc $F -o build/test_detour     test/test_detour.c
for t in relay plan map_owners charges detour; do
  printf '%-12s ' "$t"; ./build/test_$t > build/test_$t.out 2>&1 || { tail -20 build/test_$t.out; exit 1; }; tail -1 build/test_$t.out
done
# test_builds checks builds.h against the game itself:
#   gcc -o build/test_builds test/test_builds.c src/charges.c && build/test_builds path/to/zombies-arent-real.exe
[ "$1" = tests ] && exit 0

if [ ! -f $MH/src/hook.c ]; then echo "MinHook missing: run git submodule update --init"; exit 1; fi

echo "== steam_api64.dll"
x86_64-w64-mingw32-gcc -O2 -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type -Wno-unused-function \
  -shared -o build/steam_api64.dll src/fireteam.c src/relay.c src/charges.c \
  $MH/src/buffer.c $MH/src/hook.c $MH/src/trampoline.c $MH/src/hde/hde64.c -I $MH/include \
  src/exports.def -static-libgcc -s

echo "== installer"
{
  echo "#define ZAR_VERSION_W L\"$VER\""
  for f in dll:build/steam_api64.dll ini:dist/fireteam.ini readme:dist/README.txt uninstall:dist/uninstall.bat notices:THIRD_PARTY_NOTICES.txt; do
    n=${f%%:*}; p=${f#*:}
    echo "static const unsigned char zar_$n[] = {"
    od -An -v -tx1 "$p" | sed 's/ *\([0-9a-f][0-9a-f]\)/0x\1,/g'
    echo "};"
    echo "static const unsigned zar_${n}_len = sizeof zar_$n;"
  done
} > setup/payload.h
(cd setup && x86_64-w64-mingw32-windres setup.rc -O coff -o setup.res)
INST="build/Maxwell Simple Installer - Fireteam $VER.exe"
x86_64-w64-mingw32-gcc -O2 -Wall -Wextra -municode -mwindows -o "$INST" setup/setup.c setup/setup.res \
  -lshell32 -lole32 -ladvapi32 -lcomctl32 -static -s

echo "== package"
rm -rf build/Fireteam && mkdir -p build/Fireteam
cp build/steam_api64.dll dist/fireteam.ini dist/README.txt dist/install.bat dist/uninstall.bat THIRD_PARTY_NOTICES.txt LICENSE build/Fireteam/
(cd build && rm -f "fireteam-v$VER.zip" && zip -qr "fireteam-v$VER.zip" Fireteam)
(cd build && sha256sum "Maxwell Simple Installer - Fireteam $VER.exe" "fireteam-v$VER.zip" steam_api64.dll > SHA256SUMS.txt && cat SHA256SUMS.txt)
