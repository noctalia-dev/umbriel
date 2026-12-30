#!/usr/bin/env bash
# On a vertical strip without a default extent the client picks its own height: the first configure asks for none, with
# or without a title bar.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOC'
[animation]
enabled = false
[output.HEADLESS-1]
workspace_axis = "horizontal"
[[window_rule]]
match.title = "^bare$"
title_bar = "off"
[[window_rule]]
match.title = "^titled$"
title_bar = "forced"
EOC
"$UMBRIEL" msg config-reload > /dev/null

for title in bare titled; do
  log="$UMBRIEL_RUNTIME_DIR/$title.log"
  LOG_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" "$title" 640 300 > "$log" 2>&1 &
  await_window "$title"
  first=$(grep -m1 '^configured-size=' "$log")
  [[ $first =~ ^configured-size=[1-9][0-9]*x0$ ]] || {
    echo "$title: the first configure picked a height: $first"
    exit 1
  }
  "$UMBRIEL" settle
  window_by_title "$title" | jq -e '.floating | not' > /dev/null
done
