#!/usr/bin/env bash
# A shell that handles screenshot actions receives them with its own options. Umbriel delivers a capture itself only
# when the action pipes it or no shell is connected as the action runs.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

dir=$UMBRIEL_RUNTIME_DIR
log=$dir/handler.log
cat >> "$UMBRIEL_CONFIG" <<EOF
[screenshot]
path = "$dir/native/%s.png"
copy_to_clipboard = false
confirm_region = true
[keybinds]
"Print" = "screenshot-region"
"Alt+Tab" = "window-switcher-hold"
EOF
"$UMBRIEL" msg config-reload > /dev/null

pointer() { "$UMBRIEL_POINTER_CLIENT" 1280 720 "$@"; }
await_file() {
  for _ in $(seq 200); do
    compgen -G "$1" > /dev/null && return 0
    sleep 0.02
  done
  echo "missing $1"
  return 1
}
expect_no_native() {
  if compgen -G "$dir/native/*" > /dev/null; then
    echo "Umbriel delivered a capture that belongs to the shell: $1"
    exit 1
  fi
}

"$UMBRIEL_SCREENSHOT_CLIENT" handler > "$log" 2>&1 &
handler=$!
await_lines "$log" handling 1

"$UMBRIEL" msg screenshot-output > /dev/null
await_lines "$log" 'started 1 0 0' 1
await_lines "$log" 'ready 2147483649 0' 1
grep -qx 'frame 2147483649  1280x720' "$log"

# The shell turned confirmation off, so releasing the button captures.
pointer tap 99 move 120 90 press 272 move 320 230 release 272
await_lines "$log" 'started 2 3 0' 1
await_lines "$log" 'frame 2147483650  200x140' 1
await_lines "$log" 'ready 2147483650 0' 1

# A shortcut that works while the window switcher is held is handed over too.
"$UMBRIEL_SEAT_LOG_CLIENT" one > "$dir/one.log" 2>&1 &
await_window one
"$UMBRIEL" settle > /dev/null
pointer mod alt tap 15 tap 99 tap 1 mod none
await_lines "$log" 'started 3 3 0' 1
await_lines "$log" 'cancelled 2147483651' 1

if "$UMBRIEL" msg screenshot-output missing > /dev/null 2>&1; then
  echo "an unknown output was captured"
  exit 1
fi

"$UMBRIEL_SCREENSHOT_CLIENT" handler > "$dir/second.log"
grep -qx unavailable "$dir/second.log"

"$UMBRIEL" msg screenshot-output --pipe "cat > '$dir/piped.png'" > /dev/null
await_file "$dir/piped.png"
[[ $(grep -c '^started' "$log") == 3 ]]
expect_no_native "while the shell was connected"

# Losing the shell drops its selection. It must not turn into a native capture.
"$UMBRIEL" msg screenshot-region > /dev/null
await_lines "$log" 'started 4 3 0' 1
kill "$handler"
wait "$handler" 2> /dev/null || true
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" > /dev/null
pointer tap 1
expect_no_native "after the shell disconnected"

# A handler without a manager keeps the role but receives nothing.
"$UMBRIEL_SCREENSHOT_CLIENT" handler idle > "$dir/idle.log" 2>&1 &
await_lines "$dir/idle.log" handling 1
"$UMBRIEL_SCREENSHOT_CLIENT" handler > "$dir/third.log"
grep -qx unavailable "$dir/third.log"
"$UMBRIEL" msg screenshot-output > /dev/null
await_file "$dir/native/*.png"
[[ $(grep -c '^started' "$dir/idle.log") == 0 ]]
