#!/usr/bin/env bash
# harness: outputs=1
# A window rule can enable a window's border colour animation even when that animation is disabled globally, and the
# matched window inherits the event's global effect instead of animating the plain colours. Regression: the inherited
# effect lookup must use the resolved per-window enablement for every per-window event, not just windows_in/windows_out.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly DURATION_MS=5000

rule_enabled_border_config true
"$UMBRIEL" msg config-reload > /dev/null
spawn_rule_enabled_border_windows

# Animation time only moves by clock-advance. Focus the target so its border settles on the focused colour, then move
# focus away: the rule-enabled border animation runs from focused to unfocused through the inherited effect.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus "$(window_by_title border-target | jq -r .id)" > /dev/null
"$UMBRIEL" clock-advance "$DURATION_MS"
"$UMBRIEL" msg window-focus "$(window_by_title border-peer | jq -r .id)" > /dev/null
"$UMBRIEL" clock-advance "$((DURATION_MS / 2))"
read -r red green blue <<< "$(rule_enabled_border_rgb)"
if ! ((red > 200 && green < 40 && blue < 40)); then
  echo "rule-enabled border animation did not inherit the event's global effect: rgb=$red $green $blue"
  exit 1
fi

echo "a window rule enabled a globally disabled border animation and the matched window inherited the event's global effect"
