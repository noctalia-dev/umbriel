#!/usr/bin/env bash
# harness: outputs=2
# Options on a screenshot action override the settings for that capture only. A shell receives just the options that were
# given. Options that need a shell fail without one instead of being ignored.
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
"Print" = "screenshot-output --format webp"
EOF
"$UMBRIEL" msg config-reload > /dev/null

pointer() { "$UMBRIEL_POINTER_CLIENT" 2560 720 "$@"; }
await_file() {
  for _ in $(seq 200); do
    compgen -G "$1" > /dev/null && return 0
    sleep 0.02
  done
  echo "missing $1"
  return 1
}
expect_error() {
  local expected=$1
  shift
  if "$UMBRIEL" msg "$@" > "$dir/error" 2>&1 || ! grep -qF -- "$expected" "$dir/error"; then
    echo "$* did not fail with: $expected"
    cat "$dir/error"
    exit 1
  fi
}

# Without a shell. The directory is literal and relative to the caller, unlike the strftime file name.
expect_error '--annotate needs a running shell' screenshot-output --annotate
expect_error 'no screenshot destination' screenshot-output --no-save-to-file
mkdir "$dir/caller"
(cd "$dir/caller" && "$UMBRIEL" msg screenshot-output --directory '100%d' > /dev/null)
await_file "$dir/caller/100%d/*.png"
"$UMBRIEL" msg screenshot-output --pick --directory "$dir/picked" > /dev/null
pointer move 300 200 press 272 release 272
await_file "$dir/picked/*.png"
"$UMBRIEL" msg screenshot-region --no-confirm-region --directory "$dir/region" > /dev/null
pointer move 120 90 press 272 move 320 230 release 272
await_file "$dir/region/*.png"
[[ ! -e $dir/native ]]

# A version 1 shell keeps working, but cannot receive options.
"$UMBRIEL_SCREENSHOT_CLIENT" handler v1 > "$dir/v1.log" 2>&1 &
old=$!
await_lines "$dir/v1.log" handling 1
expect_error 'does not support screenshot options' screenshot-output --annotate
expect_error 'does not support screenshot options' screenshot-output --pick
"$UMBRIEL" msg screenshot-output > /dev/null
await_lines "$dir/v1.log" 'ready 2147483649 0' 1
kill "$old"
wait "$old" 2> /dev/null || true
"$UMBRIEL" settle > /dev/null

"$UMBRIEL_SCREENSHOT_CLIENT" handler > "$log" 2>&1 &
await_lines "$log" handling 1
"$UMBRIEL" msg screenshot-output --annotate --no-copy-to-clipboard > /dev/null
await_lines "$log" 'ready 2147483650 0' 1
"$UMBRIEL" msg screenshot-output > /dev/null
await_lines "$log" 'ready 2147483651 0' 1
pointer tap 99
await_lines "$log" 'ready 2147483652 0' 1
diff -u - <(grep -E '^(option|started)' "$log") <<'EOF'
option annotate true
option copy-to-clipboard false
started 2 0 0
started 3 0 0
option format webp
started 4 0 0
EOF

# The shell published a rectangle, but turned it and confirmation off.
"$UMBRIEL" msg screenshot-region --confirm-region --remember-last-region > /dev/null
await_lines "$log" 'started 5 3 0' 1
pointer tap 28
await_lines "$log" 'frame 2147483653  60x40' 1
await_lines "$log" 'ready 2147483653 0' 1
# The next region follows the shell again: nothing preselected, and releasing the button captures.
"$UMBRIEL" msg screenshot-region > /dev/null
await_lines "$log" 'started 6 3 0' 1
pointer tap 28 move 120 90 press 272 move 320 230 release 272
await_lines "$log" 'frame 2147483654  200x140' 1
await_lines "$log" 'ready 2147483654 0' 1

"$UMBRIEL" msg screenshot-output --pick > /dev/null
await_lines "$log" 'started 7 4 0' 1
pointer move 300 200 press 272 release 272
await_lines "$log" 'ready 2147483655 0' 1
# A single output leaves nothing to click.
"$UMBRIEL" msg output-disable HEADLESS-2 > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg screenshot-output --pick > /dev/null
await_lines "$log" 'started 8 0 0' 1
await_lines "$log" 'ready 2147483656 0' 1
[[ ! -e $dir/native ]]
