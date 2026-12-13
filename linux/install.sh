#!/usr/bin/env bash
# SYMBiFACE II addon for Retro Virtual Machine 2.x - Linux installer.
#
#   ./install.sh               find RVM and install the addon
#   ./install.sh --uninstall   remove it again
#
# Options:
#   --no-machine     do not add an Amstrad CPC 6128 with a SYMBiFACE II to RVM's machine list
#   --machine-dir D  where that machine goes (default: ~/SYMBiFACE II)
#   --lua-dir D      where RVM's LuaJIT looks for modules (default: /usr/local/share/lua/5.1)
#   --force          install even if RVM is not found, or while it is running
#
# RVM on Linux has no addon folder of its own: its LuaJIT searches the standard module folder
# /usr/local/share/lua/5.1, so the addon goes there (with sudo). RVM loads the addon at startup
# only through a machine in its list that has the board, so the installer adds one; the
# uninstaller takes the board out of every machine, because RVM cannot open them without
# the addon (a machine that still has the 1MB expansion or an M4 Board gets that wrapper class back).
set -euo pipefail

VERSION=1.1.1
REL=rvm/machine/amstradcpc
ADDON_REL=$REL/devices/misc

action=install
machine=1
force=0
lua_dir=/usr/local/share/lua/5.1
machine_dir=

while [ $# -gt 0 ]; do
  case "$1" in
    --uninstall) action=uninstall ;;
    --no-machine) machine=0 ;;
    --force) force=1 ;;
    --lua-dir) lua_dir=${2:?}; shift ;;
    --machine-dir) machine_dir=${2:?}; shift ;;
    -h|--help) sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "Unknown option: $1 (see --help)" >&2; exit 2 ;;
  esac
  shift
done

say() { printf '%s\n' "$*"; }
die() { printf 'SYMBiFACE II setup: %s\n' "$*" >&2; exit 1; }

# The user whose RVM settings we change, also when run with sudo
if [ "$(id -u)" -eq 0 ] && [ -n "${SUDO_USER:-}" ] && [ "$SUDO_USER" != root ]; then
  user=$SUDO_USER
  home=$(getent passwd "$user" | cut -d: -f6)
else
  user=$(id -un)
  home=$HOME
fi
as_user() { if [ "$(id -un)" = "$user" ]; then "$@"; else sudo -u "$user" -- "$@"; fi; }
[ -n "$machine_dir" ] || machine_dir="$home/SYMBiFACE II"
cfg="${RVM_CONFIG_DIR:-$home/.config/Retro Virtual Machine v2.x}" # RVM's settings (machine list)
list="$cfg/machines.lson"
addon="$lua_dir/$ADDON_REL/symbiface2"
marker="$addon/setup-machine.txt"
manifest="$addon/installed-files.txt"

# Root only where needed
priv() { if [ -w "$1" ] || { [ ! -e "$1" ] && [ -w "$(dirname "$1")" ]; }; then shift; "$@"; else shift; sudo -- "$@"; fi; }

# ------------------------------------------------------------------ finding RVM
rvm_running() { pgrep -f '(^|/)RetroVirtualMachine([[:space:]]|$)' >/dev/null 2>&1; }

find_rvm() {
  local p c
  # 1. a running RVM
  for p in $(pgrep -f '(^|/)RetroVirtualMachine([[:space:]]|$)' 2>/dev/null); do
    c=$(readlink -f "/proc/$p/exe" 2>/dev/null || true)
    [ -n "$c" ] && [ -x "$c" ] && { say "$c (running)"; return 0; }
  done
  # 2. on the PATH
  c=$(command -v RetroVirtualMachine 2>/dev/null || true)
  [ -n "$c" ] && { say "$(readlink -f "$c")"; return 0; }
  # 3. desktop entries (the .deb package installs one)
  for p in /usr/share/applications/*.desktop /usr/local/share/applications/*.desktop "$home"/.local/share/applications/*.desktop; do
    [ -f "$p" ] || continue
    c=$(sed -n 's/^Exec=//p' "$p" | head -1 | awk '{print $1}' | tr -d '"')
    case "$c" in *[Rr]etro[Vv]irtual[Mm]achine*) [ -x "$c" ] && { say "$c"; return 0; } ;; esac
  done
  # 4. common folders, and an AppImage or unpacked build in the home folder
  for c in /usr/bin/RetroVirtualMachine /usr/local/bin/RetroVirtualMachine /opt/*/RetroVirtualMachine \
           "$home"/.local/bin/RetroVirtualMachine; do
    [ -x "$c" ] && { say "$c"; return 0; }
  done
  c=$(find "$home" -maxdepth 3 -type f -iname 'RetroVirtualMachine*' -perm -u+x 2>/dev/null | head -1)
  [ -n "$c" ] && { say "$c"; return 0; }
  return 1
}

# ------------------------------------------------------------------ RVM's machine list (lson)
# The list is { 'path', 'path' } with \ and ' escaped by a backslash, one entry per line.
read_list() {
  [ -f "$list" ] || return 0
  tr -d '\r' < "$list" | awk -v q="'" '
    {
      s = $0
      i = index(s, q); if (!i) next
      s = substr(s, i + 1)
      out = ""
      for (k = 1; k <= length(s); k++) {
        ch = substr(s, k, 1)
        if (ch == "\\" && k < length(s)) { k++; out = out substr(s, k, 1); continue }
        if (ch == q) break
        out = out ch
      }
      print out
    }'
}

lson_str() { printf "'%s'" "$(printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e "s/'/\\\\'/g")"; }

write_list() { # paths, one per line, on stdin
  local tmp body
  as_user mkdir -p "$cfg"
  body=$(while IFS= read -r p; do [ -n "$p" ] && printf '  %s\n' "$(lson_str "$p")"; done)
  if [ -n "$body" ]; then
    body=$(printf '%s\n' "$body" | sed '$!s/$/,/')
  fi
  tmp=$(printf '{\n%s\n}' "$body")
  printf '%s' "$tmp" | as_user tee "$list" >/dev/null
}

is_sf2_machine() { [ -f "$1" ] && grep -q -E "\.amstradcpc\.(symbiface2\.|devices\.misc\.symbiface2')" "$1"; }

# Take the board and the wrapper class out of one machine file (keeps a .sf2bak copy)
remove_sf2_from() {
  local f=$1 out
  out=$(tr -d '\r' < "$f" | awk -v q="'" '
    { line[++n] = $0 }
    END {
      changed = 0
      while (1) {
        at = 0
        for (k = 1; k <= n; k++)
          if (line[k] ~ ( "^[ \t]*class : " q "rvm\\.machine\\.amstradcpc\\.devices\\.misc\\.symbiface2" q ",?[ \t]*$")) { at = k; break }
        if (!at) break
        match(line[at], /^[ \t]*/); ind = RLENGTH - 2; if (ind < 0) ind = 0
        pad = sprintf("%" ind "s", "")
        s = at; while (s > 1 && line[s] != pad "{") s--
        e = at; while (e < n && line[e] !~ ("^" pad "},?[ \t]*$")) e++
        if (line[s] != pad "{" || line[e] !~ ("^" pad "},?[ \t]*$")) { print "LAYOUT" > "/dev/stderr"; exit 3 }
        comma = (line[e] ~ /,[ \t]*$/)
        m = 0
        for (k = 1; k <= n; k++) if (k < s || k > e) nl[++m] = line[k]
        n = m; for (k = 1; k <= n; k++) line[k] = nl[k]
        if (!comma && s > 1 && line[s - 1] == pad "},") line[s - 1] = pad "}"
        changed = 1
      }
      # back to the wrapper class of the SmartWatch if the machine still has one, else of the 1MB
      # expansion, else to the M4 wrapper class if it still has an M4 Board, else stock
      m4 = 0; r1 = 0; sw = 0
      for (k = 1; k <= n; k++) {
        if (index(line[k], q "rvm.machine.amstradcpc.devices.misc.m4" q)) m4 = 1
        if (index(line[k], q "rvm.machine.amstradcpc.devices.mem.ram1mb" q)) r1 = 1
        if (index(line[k], q "rvm.machine.amstradcpc.devices.misc.smartwatch" q)) sw = 1
      }
      to = sw ? "rvm.machine.amstradcpc.smartwatch." : (r1 ? "rvm.machine.amstradcpc.ram1mb." : (m4 ? "rvm.machine.amstradcpc.m4." : "rvm.machine.amstradcpc."))
      for (k = 1; k <= n; k++)
        if (gsub(q "rvm\\.machine\\.amstradcpc\\.symbiface2\\.", q to, line[k])) changed = 1
      if (!changed) exit 4
      for (k = 1; k <= n; k++) print line[k]
    }') || {
    local rc=$?
    [ $rc -eq 4 ] && return 0
    say "  could not change $f (unexpected layout), left as it is"; return 0
  }
  as_user cp -f "$f" "$f.sf2bak"
  printf '%s\n' "$out" | as_user tee "$f" >/dev/null
  say "  removed the SYMBiFACE II from $f (copy kept as $f.sf2bak)"
}

register_machine() {
  local existing f
  existing=$(read_list | while IFS= read -r p; do is_sf2_machine "$p" && { printf '%s\n' "$p"; break; }; done || true)
  if [ -n "$existing" ]; then say "RVM already has a machine with the SYMBiFACE II: $existing"; return 0; fi
  f="$machine_dir/Amstrad CPC 6128 SYMBiFACE II.rvm"
  as_user mkdir -p "$machine_dir"
  if [ ! -f "$f" ]; then
    printf '%s\n' "{" \
      "  class : 'rvm.machine.amstradcpc.symbiface2.cpc6128'," \
      "  devices : {" \
      "    {" \
      "      class : 'rvm.machine.amstradcpc.devices.misc.symbiface2'," \
      "      mouse : true" \
      "    }" \
      "  }" \
      "}" | as_user tee "$f" >/dev/null
  fi
  if ! read_list | grep -qxF -- "$f"; then
    { read_list; printf '%s\n' "$f"; } | write_list
  fi
  printf '%s\n' "$f" | priv "$marker" tee "$marker" >/dev/null
  say "Added $f to RVM's machine list"
}

unregister_machines() {
  local created="" p keep="" changed=0
  [ -f "$marker" ] && created=$(head -1 "$marker")
  while IFS= read -r p; do
    if [ -n "$created" ] && [ "$p" = "$created" ]; then
      as_user rm -f -- "$p"
      as_user rmdir -- "$(dirname "$p")" 2>/dev/null || true
      say "  removed $p from RVM's machine list"
      changed=1
      continue
    fi
    is_sf2_machine "$p" && remove_sf2_from "$p"
    keep+="$p"$'\n'
  done < <(read_list)
  if [ $changed -eq 1 ]; then printf '%s' "$keep" | write_list; fi
}

# ------------------------------------------------------------------ install / uninstall
check_closed() {
  if rvm_running && [ $force -eq 0 ]; then
    die "Retro Virtual Machine is running. Close it first (it rewrites its machine list when it exits)."
  fi
}

here=$(cd "$(dirname "$0")" && pwd)
self="$here/$(basename "$0")"

if [ "$action" = install ]; then
  say "SYMBiFACE II $VERSION for Retro Virtual Machine 2.x"
  if rvm=$(find_rvm); then
    say "Found Retro Virtual Machine: $rvm"
  elif [ $force -eq 1 ]; then
    say "Retro Virtual Machine was not found; installing anyway (--force)."
  else
    die "Retro Virtual Machine was not found. Install it first (retrovirtualmachine.org), or use --force."
  fi
  check_closed
  [ -f "$here/lua/$ADDON_REL/symbiface2.lua" ] && [ -f "$here/lua/$ADDON_REL/symbiface2/sf2.so" ] ||
    die "the addon files are missing next to install.sh (lua/...)"
  # The library must be for this CPU, or RVM cannot load it (byte 18 of an ELF file: 3e = x86-64, b7 = ARM64)
  case "$(uname -m):$(od -An -tx1 -j18 -N1 "$here/lua/$ADDON_REL/symbiface2/sf2.so" | tr -d ' ')" in
    x86_64:3e|aarch64:b7|arm64:b7) ;;
    x86_64:*) die "this package is for the Raspberry Pi. On this PC use the one without arm64 in its name." ;;
    aarch64:*|arm64:*) die "this package is for x86-64 PCs. On a Raspberry Pi use the one with arm64 in its name." ;;
    *) die "this computer's CPU ($(uname -m)) is not supported: RVM and this addon need a 64-bit system." ;;
  esac

  say "Installing into $lua_dir"
  priv "$lua_dir" mkdir -p "$lua_dir"
  files=$(cd "$here/lua" && find rvm -type f | sort)
  while IFS= read -r f; do
    priv "$lua_dir" install -D -m 644 "$here/lua/$f" "$lua_dir/$f"
  done <<< "$files"
  priv "$addon" install -m 755 "$self" "$addon/install.sh"
  [ -f "$here/README.md" ] && priv "$addon" install -m 644 "$here/README.md" "$addon/README.md"
  { printf '%s\n' "$files"; printf '%s\n' "$ADDON_REL/symbiface2/install.sh" "$ADDON_REL/symbiface2/README.md"; } | sort -u |
    priv "$manifest" tee "$manifest" >/dev/null
  if [ $machine -eq 1 ]; then register_machine; fi
  say ""
  say "Done. Start Retro Virtual Machine: a CPC 464/664/6128 now has Expansions > SYMBiFACE II"
  say "in its device list. To uninstall: $addon/install.sh --uninstall"
else
  [ -f "$manifest" ] || die "the SYMBiFACE II addon is not installed in $lua_dir"
  check_closed
  say "Taking the SYMBiFACE II out of RVM's machines"
  unregister_machines
  say "Removing the addon from $lua_dir"
  while IFS= read -r f; do
    [ -n "$f" ] && priv "$lua_dir/$f" rm -f -- "$lua_dir/$f"
  done < "$manifest"
  priv "$marker" rm -f -- "$marker" "$manifest"
  # empty folders the addon created
  for d in "$addon" "$lua_dir/$REL/symbiface2/cpc464" "$lua_dir/$REL/symbiface2/cpc6128" "$lua_dir/$REL/symbiface2" \
           "$lua_dir/$ADDON_REL" "$lua_dir/$REL/devices" "$lua_dir/$REL" "$lua_dir/rvm/machine" "$lua_dir/rvm"; do
    [ -d "$d" ] && priv "$d" rmdir --ignore-fail-on-non-empty -- "$d"
  done
  say "Done."
fi
