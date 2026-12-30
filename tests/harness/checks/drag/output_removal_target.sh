#!/usr/bin/env bash
# harness: outputs=2
# A drag from one monitor to another survives losing the monitor it is over.
set -euo pipefail
source "$UMBRIEL_REPO/tests/harness/drag_output_removal_lib.sh"

drag_while_losing HEADLESS-2
echo "every kind of drag survived losing the monitor it is over"
