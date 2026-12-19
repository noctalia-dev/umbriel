#!/usr/bin/env bash
# Split the transform matrix to keep each isolated check within its time budget.
set -euo pipefail
export NATIVE_COMBINED_FLIPPED=1
source "$(dirname "${BASH_SOURCE[0]}")/native_combined_damage.sh"
