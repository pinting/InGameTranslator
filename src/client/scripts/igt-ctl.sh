#!/usr/bin/env bash
# Sends commands to a running game's overlay, e.g. from a compositor shortcut (Wayland has no
# global hotkeys). Several commands may be joined with ';'.
# Commands: scan | force_scan | auto | pause | toggle | mode | interact | clear
set -euo pipefail

CMD="${1:-scan}"
SOCK="${INGAME_TRANSLATOR_CONTROL_SOCKET:-/tmp/ingame_translator.sock}"
[[ -S "$SOCK" ]] || { echo "error: no overlay listening on $SOCK" >&2; exit 1; }
python3 -c 'import socket, sys; socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM).sendto(sys.argv[2].encode(), sys.argv[1])' "$SOCK" "$CMD"
