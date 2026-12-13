#!/usr/bin/env bash
# A virtual keyboard's plain keys must not pick up modifiers held on another keyboard.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[keybinds]
"Mod+A" = "workspace-next"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL_SEAT_LOG_CLIENT" virtual-modifiers > /dev/null 2>&1 &
await_window virtual-modifiers
focused_workspace() { "$UMBRIEL" workspaces --json | jq -r '.[] | select(.focused) | .index'; }

# Logo held on one keyboard, a plain A from another: no shortcut.
pointer_hold 1280 720 mod logo -- mod none
"$UMBRIEL_POINTER_CLIENT" 1280 720 keyboard-only mod none tap 30
"$UMBRIEL" settle
[[ $(focused_workspace) == 1 ]] || { echo "a plain virtual A ran Mod+A with Logo held on another keyboard"; exit 1; }
pointer_release

# Mod+A sent by the virtual keyboard itself still binds.
"$UMBRIEL_POINTER_CLIENT" 1280 720 keyboard-only mod logo tap 30 mod none
"$UMBRIEL" settle
[[ $(focused_workspace) == 2 ]] || { echo "Mod+A from one virtual keyboard did not bind"; exit 1; }

echo "virtual keyboards match binds against their own modifiers only"
