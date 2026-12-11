#!/usr/bin/env bash
# Send a control command to a running VK_LAYER_INGAME_TRANSLATOR instance.
# Commands: scan | force_scan | auto | pause | toggle | mode | interact | clear
# Ideal for Wayland compositor global shortcuts (Sway, Hyprland, KDE, GNOME) or Steam Deck.
set -euo pipefail

CMD="${1:-scan}"
SOCK="${INGAME_TRANSLATOR_CONTROL_SOCKET:-/tmp/ingame_translator.sock}"

if [[ ! -S "${SOCK}" ]]; then
    echo "Error: Control socket not found at ${SOCK}. Is a game running with ENABLE_INGAME_TRANSLATOR=1?" >&2
    exit 1
fi

python3 -c '
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
s.sendto(sys.argv[2].encode("utf-8"), sys.argv[1])
s.close()
' "${SOCK}" "${CMD}"
