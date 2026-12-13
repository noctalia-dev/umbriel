#!/usr/bin/env bash
# Exercises xdg-toplevel-icon-v1 and umbriel-toplevel-icon-v1 across initial
# metadata + lazy shared-memory pixel transfer, icon replacement, clearing, and
# window closure.
set -euo pipefail

readonly CLIENT="${UMBRIEL_TOPLEVEL_ICON_CLIENT:-./build-debug/tests/toplevel-icon-client}"

if [[ ! -x $CLIENT ]]; then
  echo "toplevel-icon-client is not built"
  exit 1
fi

"$CLIENT"
