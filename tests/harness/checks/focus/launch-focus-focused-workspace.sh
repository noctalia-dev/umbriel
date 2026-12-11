#!/usr/bin/env bash
# A compositor-issued launch (keybind/dock/launcher IPC) must follow the focused
# output/workspace, not the pointer-preferred one. Regression: the window opened on
# the pointer output/workspace. Late launches onto a workspace the user left must
# still stay silent; tests/workspace/pending_launches.sh covers that.
# harness: outputs=2
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly TITLE="launch-focus-focused"
readonly OUTPUT_W=2560
readonly OUTPUT_H=720

windows() { "$UMBRIEL" windows --json; }
active_id() { windows | jq -r '.[] | select(.active) | .id'; }
window_by_title() { windows | jq -r --arg t "$1" '.[] | select(.title == $t)'; }
focused_output() { "$UMBRIEL" outputs --json | jq -r '.[] | select(.focused) | .name' | head -1; }
focused_workspace() { "$UMBRIEL" workspaces --json | jq -r '[.[] | select(.focused)][0].id // empty'; }

cat >>"$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

# Keep the keyboard/output focus on the user's workspace while the pointer is on
# the other output; the launch must still follow the focused output, not the pointer.
[input.focus]
follows_mouse = "sloppy"
EOF
"$UMBRIEL" msg config-reload >/dev/null

# The harness starts with one output focused; keep it as the user's workspace and
# put the pointer on the other output (the pointer-preferred target).
focused_out=$(focused_output)
focused_ws=$(focused_workspace)
other_out=$([[ "$focused_out" == "HEADLESS-1" ]] && echo HEADLESS-2 || echo HEADLESS-1)
[[ -n "$focused_out" && -n "$focused_ws" ]] || { echo "could not read the focused output/workspace"; exit 1; }

"$POINTER" "$OUTPUT_W" "$OUTPUT_H" output "$other_out" move 100 100 >/dev/null
"$UMBRIEL" settle
# Moving the pointer also follows the output; put the keyboard/output focus back
# on the user's output while leaving the pointer on the other one.
for action in output-focus-left output-focus-right; do
  "$UMBRIEL" msg "$action" >/dev/null 2>&1 || true
  "$UMBRIEL" settle
  [[ $(focused_output) == "$focused_out" ]] && break
done
[[ $(focused_output) == "$focused_out" && $(focused_workspace) == "$focused_ws" ]] || {
  echo "focus changed while moving the pointer: $( "$UMBRIEL" outputs --json ) / $( "$UMBRIEL" workspaces --json )"
  exit 1
}

# Force the window to the focused output with a rule, while the pointer stays on
# the other output. The old pointer-preferred focus check would leave it behind;
# the focused-workspace check must bring it forward.
cat >>"$UMBRIEL_CONFIG" <<EOF

[[window_rule]]
match.title = "^${TITLE}$"
default_output = "$focused_out"
EOF
"$UMBRIEL" msg config-reload >/dev/null
"$UMBRIEL" settle

APP_ID=$TITLE "$CLIENT" "$TITLE" 400 300 >"$UMBRIEL_RUNTIME_DIR/$TITLE.log" 2>&1 &
CLIENT_PID=$!
await_window "$TITLE"
"$UMBRIEL" settle

window=$(window_by_title "$TITLE")
[[ -n "$window" ]] || { echo "window did not appear"; exit 1; }
[[ $(jq -r .output <<<"$window") == "$focused_out" ]] || { echo "window did not open on the focused output: $window"; exit 1; }
[[ $(jq -r .workspace <<<"$window") == "$focused_ws" ]] || { echo "window did not open on the focused workspace: $window"; exit 1; }
[[ $(jq -r .active <<<"$window") == "true" ]] || { echo "expected the window to own focus: $window"; exit 1; }
[[ $(active_id) == "$(jq -r .id <<<"$window")" ]] || { echo "expected $TITLE to be the active window: $(windows)"; exit 1; }

echo "a compositor-issued launch follows the focused output/workspace, not the pointer"