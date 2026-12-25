#!/usr/bin/env bash
# harness: outputs=1
# An enabled shell overview search receives unbound alphanumeric typing in the overview without focusing an armed
# focus-on-type layer. A printable non-alphanumeric key does not start search and falls through to the matching layer.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly LAYER_CLIENT="${UMBRIEL_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly SEARCH_CLIENT="${UMBRIEL_OVERVIEW_SEARCH_CLIENT:-./build-debug/tests/overview-search-client}"
readonly KEY_LOG="$UMBRIEL_RUNTIME_DIR/layer-search-keys.log"
readonly LAYER_LOG="$UMBRIEL_RUNTIME_DIR/layer-search-layer.log"
readonly SEARCH_LOG="$UMBRIEL_RUNTIME_DIR/layer-search-shell.log"
readonly OVERVIEW_EVENTS="$UMBRIEL_RUNTIME_DIR/layer-search-overview.log"

if [[ ! -x $POINTER || ! -x $LAYER_CLIENT || ! -x $SEARCH_CLIENT ]]; then
  echo "layer search helpers are not available"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[[layer_rule]]
match.namespace = "^umbriel-output-restore-regression$"
match.layer = "overlay"
focus_on_type_in_overview = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

"$UMBRIEL" subscribe overview > "$OVERVIEW_EVENTS" 2>&1 &
for _ in $(seq 40); do
  [[ -s $OVERVIEW_EVENTS ]] && break
  sleep 0.05
done
wait_overview() {
  local want=$1 state=
  for _ in $(seq 60); do
    state=$(jq -r 'select(.event == "overview") | .data.open' "$OVERVIEW_EVENTS" 2>/dev/null | tail -n 1)
    [[ $state == "$want" ]] && return 0
    sleep 0.05
  done
  echo "expected overview open=$want, got '${state:-none}': $(tr '\n' '|' < "$OVERVIEW_EVENTS")"
  return 1
}

mkfifo "$UMBRIEL_RUNTIME_DIR/search-keys.fifo" "$UMBRIEL_RUNTIME_DIR/search-layer.fifo"
"$POINTER" 1280 720 keyboard-only \
  mark started hold \
  tap 16 tap 24 mark search-typing hold \
  tap 52 mark non-alnum hold \
  < "$UMBRIEL_RUNTIME_DIR/search-keys.fifo" > "$KEY_LOG" 2>&1 &
exec {key_fd}> "$UMBRIEL_RUNTIME_DIR/search-keys.fifo"
await_events "$KEY_LOG" started 1 "the virtual keyboard"

layer_keyboard() {
  local fd=$1 label=$2 mode=$3
  printf 'keyboard %s %s\n' "$label" "$mode" >&"$fd"
  await_lines "$LAYER_LOG" "done $label callbacks 1" 1
}

sync_layer() {
  local fd=$1 label=$2
  printf 'frames %s 1\n' "$label" >&"$fd"
  await_lines "$LAYER_LOG" "done $label callbacks 1" 1
}

advance_keyboard() {
  local label=$1
  printf '\n' >&"$key_fd"
  await_events "$KEY_LOG" "$label" 1 "the virtual keyboard phase '$label'"
}

"$POINTER" 1280 720 output HEADLESS-1 move 100 100 > /dev/null 2>&1
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview true

LAYER_CONTROL=1 "$LAYER_CLIENT" HEADLESS-1 0 overlay-layer keyboard=none \
  < "$UMBRIEL_RUNTIME_DIR/search-layer.fifo" > "$LAYER_LOG" 2>&1 &
exec {layer_fd}> "$UMBRIEL_RUNTIME_DIR/search-layer.fifo"
await_events "$LAYER_LOG" ready 1 "the matching overlay layer"
layer_keyboard "$layer_fd" arm on-demand
if [[ $(events "$LAYER_LOG" keyboard-enter) != 0 ]]; then
  echo "arming on_demand took focus before typing"
  exit 1
fi

"$SEARCH_CLIENT" > "$SEARCH_LOG" 2>&1 &
await_events "$SEARCH_LOG" ready 1 "the overview search shell"

# Alphanumeric typing starts shell search instead of focusing the armed layer; a second key continues the search.
advance_keyboard search-typing
await_events "$SEARCH_LOG" 'start q$' 1 "the overview search start"
await_events "$SEARCH_LOG" 'key 111 0$' 1 "the continued overview search key"
sync_layer "$layer_fd" search-typing-layer
if [[ $(events "$LAYER_LOG" keyboard-enter) != 0 \
  || $(events "$LAYER_LOG" 'keyboard-key code=16 state=') != 0 \
  || $(events "$LAYER_LOG" 'keyboard-key code=24 state=') != 0 ]]; then
  echo "alphanumeric typing focused the layer instead of the overview search"
  exit 1
fi

# Reset overview search while the layer stays armed, then type a printable non-alphanumeric key as the first key.
# It does not start shell search, so focus-on-type takes it.
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview false
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
wait_overview true
advance_keyboard non-alnum
await_events "$LAYER_LOG" 'keyboard-enter keys=0' 1 "the matching layer for non-alphanumeric typing"
await_events "$LAYER_LOG" 'keyboard-key code=52 state=1' 1 "the matching layer for non-alphanumeric typing"
await_events "$LAYER_LOG" 'keyboard-key code=52 state=0' 1 "the matching layer for non-alphanumeric typing"
sync_layer "$layer_fd" non-alnum-layer
if [[ $(events "$SEARCH_LOG" 'start ') != 1 || $(events "$SEARCH_LOG" 'key ') != 1 ]]; then
  echo "a non-alphanumeric key reached the overview search: $(tr '\n' '|' < "$SEARCH_LOG")"
  exit 1
fi

echo "overview search takes alphanumeric typing while focus-on-type takes printable non-alphanumeric keys"
