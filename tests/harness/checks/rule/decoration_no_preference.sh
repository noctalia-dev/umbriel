#!/usr/bin/env bash
# A client that negotiates decorations without a preference draws its own controls only while title bars are off.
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
spawn choice-client client
title_bar_wait_field choice-unset title_bar false
title_bar_wait_field choice-rule-off title_bar false
title_bar_wait_field choice-rule-on title_bar true
title_bar_wait_field choice-server title_bar false
title_bar_wait_field choice-client title_bar false
# The first answer is already right, so no client opens with the wrong controls.
wait_modes choice-unset '1'
wait_modes choice-rule-off '1'
wait_modes choice-rule-on '2'

for step in 'on:1 2' 'off:1 2 1' 'negotiated:1 2 1 2' 'forced:1 2 1 2'; do
  mode=${step%%:*}
  set_mode "$mode"
  wait_modes choice-unset "${step#*:}"
  [[ $mode == off ]] && shown=false || shown=true
  title_bar_wait_field choice-unset title_bar "$shown"
done

# Rules and explicit requests keep their answer across every global mode.
"$UMBRIEL" settle > /dev/null
wait_modes choice-rule-off '1'
wait_modes choice-rule-on '2'
wait_modes choice-server '2'
wait_modes choice-client '1'
echo 'clients without a decoration preference follow the effective title bar mode'
