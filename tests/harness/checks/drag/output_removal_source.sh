#!/usr/bin/env bash
# harness: outputs=2
# A drag from one monitor to another survives losing the monitor it came from.
set -euo pipefail
source "$UMBRIEL_REPO/tests/harness/drag_output_removal_lib.sh"

drag_while_losing HEADLESS-1
echo "every kind of drag survived losing the monitor it came from"
