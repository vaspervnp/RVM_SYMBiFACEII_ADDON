#!/usr/bin/env bash
# Builds sf2.so and the Linux package: dist/symbiface2-rvm-linux-<version>.tar.gz
# (on or for a Raspberry Pi: symbiface2-rvm-linux-arm64-<version>.tar.gz)
#   linux/build-linux.sh
# Needs gcc. The package holds install.sh, the README and the lua/ tree with the library.
#   CC="zig cc -target aarch64-linux-gnu.2.28 -s" linux/build-linux.sh   on a PC, for the Pi
# The CPU is whatever $CC (default: gcc) builds for: x86-64, or arm64 for the Raspberry Pi.
set -euo pipefail
CC=${CC:-gcc}
top=$(cd "$(dirname "$0")/.." && pwd)
ver=$(sed -n 's/^VERSION=//p' "$top/linux/install.sh")
# plain char is unsigned on ARM; make it the same everywhere
case $(echo __aarch64__ | $CC -E -P -x c -) in
  1) name=symbiface2-rvm-linux-arm64-$ver ;;
  *) name=symbiface2-rvm-linux-$ver ;;
esac
build=$top/build/linux
stage=$build/$name
mem=lua/rvm/machine/amstradcpc/devices/misc

rm -rf "$stage"
mkdir -p "$stage/$mem/symbiface2" "$top/dist"
$CC -O2 -fsigned-char -Wall -Wextra -shared -fPIC -fvisibility=hidden -o "$build/sf2.so" "$top/src/sf2.c"
cp -r "$top/lua/rvm" "$stage/lua/"
cp "$build/sf2.so" "$stage/$mem/symbiface2/sf2.so"
cp "$top/linux/install.sh" "$stage/install.sh"
cp "$top/README.md" "$stage/README.md"
# Lua and shell files may have been edited on Windows
find "$stage" -type f \( -name '*.lua' -o -name '*.sh' -o -name '*.md' \) -exec sed -i 's/\r$//' {} +
chmod 755 "$stage/install.sh"
tar -C "$build" -czf "$top/dist/$name.tar.gz" "$name"
echo "Built $top/dist/$name.tar.gz"
