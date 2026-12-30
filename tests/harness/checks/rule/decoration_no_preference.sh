#!/usr/bin/env bash
# With prefer_no_csd, a client that leaves the choice to Umbriel stays server-side even with title bars off.
set -euo pipefail
source "$(dirname "$UMBRIEL_HARNESS_LIB")/title_bar.sh"
title_bar_config
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[[window_rule]]
match.title = "^choice-rule-off$"
title_bar = "off"
[[window_rule]]
match.title = "^choice-rule-on$"
title_bar = "on"
CONFIG
set_mode() {
  sed -i '/^\[appearance.title_bar\]$/ { n; s/mode = "[^"]*"/mode = "'"$1"'"/; }' "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
}
spawn() {
  env XDG_DECORATION="$2" "$UMBRIEL_FRACTIONAL_CLIENT" "$1" 480 300 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
}
# The decoration modes the client was sent, in order: 1 is client-side, 2 is server-side. A configure sent before the
# client acknowledged the previous one repeats its mode, so repeats count once.
wait_modes() {
  local title=$1 expected=$2 actual=
  for _ in $(seq 120); do
    actual=$(sed -n 's/^decoration //p' "$UMBRIEL_RUNTIME_DIR/$title.log" | uniq | paste -sd ' ')
    [[ $actual == "$expected" ]] && return 0
    sleep 0.025
  done
  echo "$title: expected decoration modes '$expected', got '$actual'"
  return 1
}

set_mode off
spawn choice-unset unset
spawn choice-rule-off unset
spawn choice-rule-on unset
spawn choice-server server
mkfifo "$UMBRIEL_RUNTIME_DIR/control"
exec {control}<>"$UMBRIEL_RUNTIME_DIR/control"
env DECORATION_CONTROL=1 XDG_DECORATION=client "$UMBRIEL_FRACTIONAL_CLIENT" choice-client 480 300 \
  <&"$control" > "$UMBRIEL_RUNTIME_DIR/choice-client.log" 2>&1 &
title_bar_wait_field choice-unset title_bar false
title_bar_wait_field choice-rule-off title_bar false
title_bar_wait_field choice-rule-on title_bar true
title_bar_wait_field choice-server title_bar false
title_bar_wait_field choice-client title_bar false
# Neither a global nor a per-window off mode should ask the client to draw controls on its first configure.
wait_modes choice-unset '2'
wait_modes choice-rule-off '2'
wait_modes choice-rule-on '2'

for mode in on negotiated forced off; do
  set_mode "$mode"
  [[ $mode == off ]] && shown=false || shown=true
  title_bar_wait_field choice-unset title_bar "$shown"
done

# Changing the bar only affects what Umbriel draws.
"$UMBRIEL" settle > /dev/null
wait_modes choice-unset '2'
wait_modes choice-rule-off '2'
wait_modes choice-rule-on '2'
wait_modes choice-server '2'
wait_modes choice-client '1'

# Unsetting an explicit request restores the preference in effect when this client connected.
sed -i '/^\[appearance\]$/a prefer_no_csd = false' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
printf 'xdg unset\n' >&"$control"
wait_modes choice-client '1 2'
title_bar_wait_field choice-client title_bar false
echo 'prefer_no_csd applies across title bar changes and after a client unsets its preference'
