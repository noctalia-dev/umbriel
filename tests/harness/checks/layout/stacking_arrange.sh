#!/usr/bin/env bash
# workspace-arrange tiles eligible stacking windows with the focused one first, and leaves pinned and minimized ones.
set -euo pipefail
source "$(dirname "$UMBRIEL_HARNESS_LIB")/title_bar.sh"
cat >>"$UMBRIEL_CONFIG" <<'CONFIG'
[layout]
mode = "stacking"
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
[appearance.title_bar]
mode = "off"
CONFIG
"$UMBRIEL" msg config-reload >/dev/null
box() { title_bar_window "$1" | jq -r '"\(.w)x\(.h)+\(.x)+\(.y)"'; }
id() { title_bar_window "$1" | jq -r .id; }
for title in a b pinned minimized; do
  "$UMBRIEL_FRACTIONAL_CLIENT" "$title" 300 200 >"$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  await_window "$title"
  if [[ $title == pinned ]]; then
    "$UMBRIEL" msg window-toggle-pinned >/dev/null
  fi
done
"$UMBRIEL" msg window-minimize "$(id minimized)" >/dev/null
title_bar_wait_field minimized minimized true
"$UMBRIEL" msg window-focus "$(id b)" >/dev/null
"$UMBRIEL" settle >/dev/null
pinned_box=$(box pinned)
minimized_box=$(box minimized)

"$UMBRIEL" msg workspace-arrange master >/dev/null
"$UMBRIEL" settle >/dev/null
title_bar_wait_box b 691x704+8+8
title_bar_wait_box a 565x704+707+8
title_bar_wait_box pinned "$pinned_box"
title_bar_wait_box minimized "$minimized_box"
title_bar_wait_field minimized minimized true

"$UMBRIEL" msg workspace-arrange scrolling >/dev/null
title_bar_wait_box b 628x704+8+8
title_bar_wait_box a 628x704+644+8

"$UMBRIEL" msg workspace-set-layout master >/dev/null
if "$UMBRIEL" msg workspace-arrange master >/dev/null 2>&1; then
  echo "workspace-arrange succeeded outside the stacking layout"
  exit 1
fi
