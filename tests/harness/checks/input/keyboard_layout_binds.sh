#!/usr/bin/env bash
# Non-Latin layouts match printable binds by physical position in the first
# ASCII layout; Latin layouts keep matching the symbol of the active layout.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[output.HEADLESS-1]
workspaces = 4

[keybinds]
"Mod+2" = "workspace-switch --index 2"
"Mod+6" = "workspace-switch --index 4"
"Mod+Minus" = "workspace-switch --index 3"
"Mod+Cyrillic_ef" = "workspace-switch --index 3"
"Mod+Z" = "workspace-switch --index 2"
"Mod+Y" = "workspace-switch --index 3"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly KEY_2=3
readonly KEY_6=7
readonly KEY_MINUS=12
readonly KEY_A=30
readonly KEY_Y=21
readonly KEY_Z=44
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"

focused_workspace() { "$UMBRIEL" workspaces --json | jq -r '.[] | select(.focused) | .index'; }

wait_focused() {
  local want=$1
  for _ in $(seq 60); do
    [[ $(focused_workspace) == "$want" ]] && return 0
    sleep 0.05
  done
  echo "expected workspace $want, got $(focused_workspace)"
  return 1
}

reset_workspace() {
  "$UMBRIEL" msg workspace-switch --index 1 > /dev/null
  wait_focused 1
}

# The virtual keyboard carries its own keymap instead of the compositor keymap.
keys_with_layout() {
  local layout=$1 variant=$2
  shift 2
  XKB_DEFAULT_LAYOUT="$layout" XKB_DEFAULT_VARIANT="$variant" \
    "$POINTER" "$OUTPUT_W" "$OUTPUT_H" keyboard-only "$@"
}

# Russian typewriter first, us second: active key 2 types minus and key 6 types
# comma, but Mod+2 and Mod+6 follow the us key positions.
keys_with_layout "ru,us" "typewriter," mod logo tap "$KEY_2" mod none
wait_focused 2
reset_workspace

keys_with_layout "ru,us" "typewriter," mod logo tap "$KEY_6" mod none
wait_focused 4
reset_workspace

# The physical minus key types exclam in Russian and still binds Mod+Minus.
keys_with_layout "ru,us" "typewriter," mod logo tap "$KEY_MINUS" mod none
wait_focused 3
reset_workspace

# The active Russian layout still supplies non-ASCII keysyms such as Cyrillic_ef.
keys_with_layout "ru,us" "typewriter," mod logo tap "$KEY_A" mod none
wait_focused 3
reset_workspace

# German is a Latin layout, so the active layout keeps driving the symbols.
keys_with_layout "de,us" "" mod logo tap "$KEY_Y" mod none
wait_focused 2
reset_workspace

keys_with_layout "de,us" "" mod logo tap "$KEY_Z" mod none
wait_focused 3
reset_workspace

echo "non-Latin layouts match physical positions and Latin layouts keep active symbols"
