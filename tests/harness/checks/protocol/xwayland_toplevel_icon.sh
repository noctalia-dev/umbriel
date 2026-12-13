#!/usr/bin/env bash
# harness: xwayland=true
# An X11 window's _NET_WM_ICON reaches umbriel-toplevel-icon-v1 observers: the largest image premultiplied, then its
# replacement, a malformed property followed by a valid one, its removal, and the window's closure.
set -euo pipefail

"$UMBRIEL_TOPLEVEL_ICON_CLIENT" --x11
