#!/usr/bin/env bash
# harness: outputs=1
# A window rule can enable a window's border colour animation even when that animation is disabled globally, and the
# matched window inherits the event's global effect instead of animating the plain colours. Regression: the inherited
# effect lookup must use the resolved per-window enablement for every per-window event, not just windows_in/windows_out.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

rule_enabled_border_config true
"$UMBRIEL" msg config-reload > /dev/null
spawn_rule_enabled_border_windows

assert_rule_enabled_border_effect "rule-enabled border animation did not inherit the event's global effect"

echo "a window rule enabled a globally disabled border animation and the matched window inherited the event's global effect"
