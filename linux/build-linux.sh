#!/usr/bin/env bash
# Builds sf2.so and the Linux package: dist/symbiface2-rvm-linux-<version>.tar.gz
#   linux/build-linux.sh
# Needs gcc. The package holds install.sh, the README and the lua/ tree with the library.
set -euo pipefail
top=$(cd "$(dirname "$0")/.." && pwd)
ver=$(sed -n 's/^VERSION=//p' "$top/linux/install.sh")
name=symbiface2-rvm-linux-$ver
build=$top/build/linux
stage=$build/$name
mem=lua/rvm/machine/amstradcpc/devices/misc

rm -rf "$stage"
mkdir -p "$stage/$mem/symbiface2" "$top/dist"
gcc -O2 -Wall -Wextra -shared -fPIC -fvisibility=hidden -o "$build/sf2.so" "$top/src/sf2.c"
cp -r "$top/lua/rvm" "$stage/lua/"
cp "$build/sf2.so" "$stage/$mem/symbiface2/sf2.so"
cp "$top/linux/install.sh" "$stage/install.sh"
cp "$top/README.md" "$stage/README.md"
# Lua and shell files may have been edited on Windows
find "$stage" -type f \( -name '*.lua' -o -name '*.sh' -o -name '*.md' \) -exec sed -i 's/\r$//' {} +
chmod 755 "$stage/install.sh"
tar -C "$build" -czf "$top/dist/$name.tar.gz" "$name"
echo "Built $top/dist/$name.tar.gz"
