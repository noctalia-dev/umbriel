#!/usr/bin/env bash
# harness: outputs=2
# Global workspace identity: unique names across outputs, home_output, persistent=false materialization & pruning,
# --create, --pull (moves only the pulled workspace), canonical insertion order, workspace-return-home,
# workspace-focus-last across outputs and after overview browsing, and immutable ws-<N> IDs with updated window output
# on transfer (#747).
set -euo pipefail

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[output.HEADLESS-1]
workspaces = ["1", "2"]

[output.HEADLESS-2]
workspaces = ["3", "4"]

[[workspace]]
name = "gaming"
home_output = "HEADLESS-2"
persistent = false
order = 10
EOF

"$UMBRIEL" msg config-reload > /dev/null

ws_names_on() {
  "$UMBRIEL" workspaces --json | jq -r --arg out "$1" '[.[] | select(.output == $out) | .name] | join(",")'
}

ws_field() {
  "$UMBRIEL" workspaces --json | jq -r --arg name "$1" --arg field "$2" '.[] | select(.name == $name) | .[$field]'
}

ws_exists() {
  "$UMBRIEL" workspaces --json | jq -e --arg name "$1" 'any(.[]; .name == $name)' > /dev/null
}

active_ws_on() {
  "$UMBRIEL" workspaces --json | jq -r --arg out "$1" '.[] | select(.output == $out and .active) | .name'
}

focused_ws_name() {
  "$UMBRIEL" workspaces --json | jq -r '.[] | select(.focused) | .name'
}

wait_for_window() {
  local title=$1
  for _ in $(seq 60); do
    if "$UMBRIEL" windows --json | jq -e --arg t "$title" 'any(.[]; .title == $t)' > /dev/null; then
      return 0
    fi
    sleep 0.05
  done
  echo "timed out waiting for window '$title'"
  return 1
}

# 1. Persistent workspaces materialize on their home outputs; persistent=false does not.
if [[ $(ws_names_on HEADLESS-1) != "1,2" ]]; then
  echo "HEADLESS-1 initial workspaces: got $(ws_names_on HEADLESS-1), want 1,2"
  exit 1
fi
if [[ $(ws_names_on HEADLESS-2) != "3,4" ]]; then
  echo "HEADLESS-2 initial workspaces: got $(ws_names_on HEADLESS-2), want 3,4"
  exit 1
fi
if ws_exists gaming; then
  echo "persistent=false workspace 'gaming' should not exist before use"
  exit 1
fi

# 2. Cross-output switch by global name focuses target output and activates workspace.
"$UMBRIEL" msg workspace-switch 1 > /dev/null
"$UMBRIEL" msg workspace-switch 3 > /dev/null
if [[ $(focused_ws_name) != "3" ]]; then
  echo "expected focused workspace '3', got '$(focused_ws_name)'"
  exit 1
fi

# 3. Cross-output workspace-focus-last returns to '1' on HEADLESS-1.
"$UMBRIEL" msg workspace-focus-last > /dev/null
if [[ $(focused_ws_name) != "1" ]]; then
  echo "workspace-focus-last expected '1', got '$(focused_ws_name)'"
  exit 1
fi

# 3b. back_and_forth returns to the focused output's previous workspace after focus reached that output without a
#     workspace switch, not to the other output's last switch.
printf '\n[workspaces]\nback_and_forth = true\n' >> "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-switch 4 > /dev/null
"$UMBRIEL" msg output-focus-next > /dev/null
"$UMBRIEL" msg workspace-switch 2 > /dev/null
"$UMBRIEL" msg workspace-switch 2 > /dev/null
if [[ $(focused_ws_name) != "1" ]]; then
  echo "back_and_forth after an output focus change expected '1', got '$(focused_ws_name)'"
  exit 1
fi

# 3c. Selecting the active workspace right after an output focus change, with no switch on the new output yet, returns
#     to that output's previous workspace. It must not bounce to the output focus came from and switch it instead.
"$UMBRIEL" msg output-focus-next > /dev/null
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
if [[ $(active_ws_on HEADLESS-2) != "3" || $(active_ws_on HEADLESS-1) != "1" ]]; then
  echo "back_and_forth on a freshly focused output: want HEADLESS-1=1 HEADLESS-2=3," \
    "got HEADLESS-1=$(active_ws_on HEADLESS-1) HEADLESS-2=$(active_ws_on HEADLESS-2)"
  exit 1
fi
if [[ $(focused_ws_name) != "3" ]]; then
  echo "back_and_forth on a freshly focused output moved focus: want '3', got '$(focused_ws_name)'"
  exit 1
fi

# 3d. Selecting a workspace another output already shows only focuses it; back_and_forth does not switch that output.
"$UMBRIEL" msg workspace-switch 1 > /dev/null
if [[ $(active_ws_on HEADLESS-1) != "1" || $(active_ws_on HEADLESS-2) != "3" || $(focused_ws_name) != "1" ]]; then
  echo "switch to a workspace shown on another output: want HEADLESS-1=1 HEADLESS-2=3 focused=1," \
    "got HEADLESS-1=$(active_ws_on HEADLESS-1) HEADLESS-2=$(active_ws_on HEADLESS-2) focused=$(focused_ws_name)"
  exit 1
fi
four=$(ws_field 4 id)
"$UMBRIEL" workspace-activate "$four" HEADLESS-2
[[ $(focused_ws_name) == 4 ]]
"$UMBRIEL" workspace-activate "$four" HEADLESS-2
[[ $(focused_ws_name) == 4 ]]

sed -i 's/back_and_forth = true/back_and_forth = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

# 4. Switching to declared persistent=false workspace materializes it on its home_output in canonical order,
#    and leaving it while empty prunes it.
"$UMBRIEL" msg workspace-switch gaming > /dev/null
if [[ $(ws_field gaming output) != "HEADLESS-2" ]]; then
  echo "expected 'gaming' on HEADLESS-2, got '$(ws_field gaming output)'"
  exit 1
fi
if [[ $(ws_names_on HEADLESS-2) != "3,4,gaming" ]]; then
  echo "HEADLESS-2 order with gaming: got $(ws_names_on HEADLESS-2), want 3,4,gaming"
  exit 1
fi
gaming=$(ws_field gaming id)
"$UMBRIEL" msg workspace-switch 3 > /dev/null
if "$UMBRIEL" workspace-activate "$gaming" HEADLESS-2 2>/dev/null; then
  echo "activated a pruned workspace"
  exit 1
fi
if ws_exists gaming; then
  echo "empty persistent=false workspace 'gaming' was not pruned after leaving"
  exit 1
fi

# 5. --create makes an ad-hoc runtime named workspace on the focused output and prunes when empty & inactive.
"$UMBRIEL" msg workspace-switch temp --create > /dev/null
if [[ $(ws_field temp output) != "HEADLESS-2" ]]; then
  echo "expected --create 'temp' on HEADLESS-2, got '$(ws_field temp output)'"
  exit 1
fi
"$UMBRIEL" msg workspace-switch 3 > /dev/null
if ws_exists temp; then
  echo "empty runtime workspace 'temp' was not pruned after leaving"
  exit 1
fi

# 6. Moving a populated workspace to another output keeps its immutable ws-* ID, never duplicates it,
#    inserts in canonical order, and updates window output (#747).
foot --title="traveller" sh -c 'sleep 120' > /dev/null 2>&1 &
wait_for_window traveller
ws3_id=$(ws_field 3 id)
if [[ $ws3_id != ws-* ]]; then
  echo "expected immutable ws-* id for '3', got '$ws3_id'"
  exit 1
fi

"$UMBRIEL" msg workspace-move-to-output HEADLESS-1 3 > /dev/null
if [[ $(ws_names_on HEADLESS-1) != "1,2,3" ]]; then
  echo "HEADLESS-1 order after moving '3': got $(ws_names_on HEADLESS-1), want 1,2,3"
  exit 1
fi
if [[ $(ws_names_on HEADLESS-2) != "4" ]]; then
  echo "HEADLESS-2 should no longer have '3': got $(ws_names_on HEADLESS-2), want 4"
  exit 1
fi
if [[ $(ws_field 3 id) != "$ws3_id" ]]; then
  echo "workspace '3' id changed across move: got $(ws_field 3 id), want $ws3_id"
  exit 1
fi
win_check=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "traveller") | "\(.output):\(.workspace)"')
if [[ $win_check != "HEADLESS-1:$ws3_id" ]]; then
  echo "window did not follow moved workspace: got '$win_check', want 'HEADLESS-1:$ws3_id'"
  exit 1
fi

if "$UMBRIEL" workspace-activate "$ws3_id" HEADLESS-2 2>/dev/null; then
  echo "activated a moved workspace on its old output"
  exit 1
fi
"$UMBRIEL" workspace-activate "$ws3_id" HEADLESS-1
[[ $(focused_ws_name) == 3 ]]

# 6b. Browsing in the overview counts as one switch, so the way back is the workspace it was opened on.
"$UMBRIEL" msg workspace-switch 1 > /dev/null
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" msg workspace-next > /dev/null
"$UMBRIEL" msg workspace-next > /dev/null
"$UMBRIEL" msg overview-close > /dev/null
if [[ $(focused_ws_name) != "3" || $(ws_field 1 previous) != "true" ]]; then
  echo "browsing from 1 to 3 should make 1 the previous workspace: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
"$UMBRIEL" msg workspace-focus-last > /dev/null
if [[ $(focused_ws_name) != "1" ]]; then
  echo "workspace-focus-last after browsing from 1 to 3 expected '1', got '$(focused_ws_name)'"
  exit 1
fi

# 6c. Browsing back to the workspace the overview was opened on leaves the history alone.
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" msg workspace-next > /dev/null
"$UMBRIEL" msg workspace-previous > /dev/null
"$UMBRIEL" msg overview-close > /dev/null
if [[ $(ws_field 3 previous) != "true" ]]; then
  echo "browsing back to 1 should keep 3 as the previous workspace: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
"$UMBRIEL" msg workspace-focus-last > /dev/null
if [[ $(focused_ws_name) != "3" ]]; then
  echo "workspace-focus-last after browsing back to 1 expected '3', got '$(focused_ws_name)'"
  exit 1
fi

# 6d. A window picked on the other output while the pointer stays here is not a switch, so the way back is still the
#     workspace focused before this one.
"$UMBRIEL" msg workspace-switch 1 > /dev/null
"$UMBRIEL" msg workspace-switch 4 > /dev/null
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL_POINTER_CLIENT" 1280 720 tap 2
"$UMBRIEL" settle > /dev/null
if [[ $(active_ws_on HEADLESS-1) != "3" || $(focused_ws_name) != "4" ]]; then
  echo "picking 'traveller' should show 3 on HEADLESS-1 and leave the pointer on 4: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
"$UMBRIEL" msg workspace-focus-last > /dev/null
if [[ $(focused_ws_name) != "1" ]]; then
  echo "workspace-focus-last after picking a window on the other output expected '1', got '$(focused_ws_name)'"
  exit 1
fi

# 6e. With the cursor following focus, the same pick is a switch, so the way back is the workspace browsing began on.
"$UMBRIEL" config set input.cursor.follows_focus true > /dev/null
"$UMBRIEL" msg workspace-switch 4 > /dev/null
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" msg workspace-switch gaming > /dev/null
"$UMBRIEL_POINTER_CLIENT" 1280 720 tap 2
"$UMBRIEL" settle > /dev/null
if [[ $(focused_ws_name) != "3" ]]; then
  echo "picking 'traveller' with follows_focus expected '3' focused, got '$(focused_ws_name)'"
  exit 1
fi
"$UMBRIEL" msg workspace-focus-last > /dev/null
if [[ $(focused_ws_name) != "4" ]]; then
  echo "workspace-focus-last after browsing from 4 and following a pick expected '4', got '$(focused_ws_name)'"
  exit 1
fi
"$UMBRIEL" config unset input.cursor.follows_focus > /dev/null

# 7. --pull on an active remote workspace moves only that workspace; the pulling output keeps its own.
"$UMBRIEL" msg workspace-switch 3 > /dev/null
"$UMBRIEL" msg workspace-switch 4 > /dev/null
"$UMBRIEL" msg workspace-switch 3 --pull > /dev/null
if [[ $(ws_field 3 output) != "HEADLESS-2" || $(ws_field 4 output) != "HEADLESS-2" ]]; then
  echo "--pull did not move only 3: 3=$(ws_field 3 output), 4=$(ws_field 4 output)"
  exit 1
fi

# 8. workspace-return-home --all restores all moved workspaces to their home outputs in canonical order.
"$UMBRIEL" msg workspace-return-home --all > /dev/null
if [[ $(ws_names_on HEADLESS-1) != "1,2" || $(ws_names_on HEADLESS-2) != "3,4" ]]; then
  echo "workspace-return-home --all failed: H1=$(ws_names_on HEADLESS-1), H2=$(ws_names_on HEADLESS-2)"
  exit 1
fi

# 9. A declared workspace whose home output is absent materializes on a fallback with its home's layout, and keeps
#    it when the home connects and the workspace returns there.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output.HEADLESS-3]
workspaces = ["5"]
layout.mode = "master"
EOF
"$UMBRIEL" msg config-reload > /dev/null
if [[ $(ws_field 5 output) == "HEADLESS-3" || $(ws_field 5 layout) != "master" ]]; then
  echo "fallback '5' did not take its absent home's layout: $("$UMBRIEL" workspaces --json)"
  exit 1
fi
"$UMBRIEL" output-create HEADLESS-3 > /dev/null
"$UMBRIEL" settle > /dev/null
if [[ $(ws_field 5 output) != "HEADLESS-3" || $(ws_field 5 layout) != "master" ]]; then
  echo "'5' did not return home with its home layout: $("$UMBRIEL" workspaces --json)"
  exit 1
fi

# 10. Switches on an output connected while the overview is open keep their previous workspace after it closes.
"$UMBRIEL" output-destroy HEADLESS-3 > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" output-create HEADLESS-3 > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg workspace-switch 5 > /dev/null
"$UMBRIEL" msg workspace-switch temp --create > /dev/null
"$UMBRIEL" msg overview-close > /dev/null
if [[ $(active_ws_on HEADLESS-3) != "temp" || $(ws_field 5 previous) != "true" ]]; then
  echo "switching from 5 to temp on a new output should make 5 the previous one: $("$UMBRIEL" workspaces --json)"
  exit 1
fi

echo "global workspace identity, home_output, persistent=false, --create, --pull, return-home, and focus-last verified"
