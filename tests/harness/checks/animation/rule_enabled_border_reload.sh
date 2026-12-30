#!/usr/bin/env bash
# harness: outputs=1
# A reload that enables a window's border animation through a rule alone must prepare the shader that animation
# inherits, exactly as a rule enabled in the initial configuration does. Regression: the preparation invalidation must
# cover the enablement of movement, border and dimming, not only opening and closing.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

rule_enabled_border_config false
"$UMBRIEL" msg config-reload > /dev/null
spawn_rule_enabled_border_windows

# Only the matching rule enables the border animation, and only through this reload. No effect is named by the change,
# so the registry has to re-prepare from the enablement flag alone.
sed -i 's/^animation\.border\.enabled = false$/animation.border.enabled = true/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

assert_rule_enabled_border_effect "a rule-only reload that enabled a border animation did not prepare the effect it inherits"

echo "a rule-only reload that enabled a border animation prepared the shader that animation inherits"
