#!/bin/sh
# Keep Wayland on the session socket when giving Mime a private runtime directory.
set -eu
if [ "$#" -lt 2 ] || [ "${1#/}" = "$1" ]; then
    echo "Usage: $0 /new/runtime/directory command [args...]" >&2
    exit 2
fi

display=${WAYLAND_DISPLAY:-wayland-0}
case "$display" in
    /*) ;;
    *) display="${XDG_RUNTIME_DIR:?Run from the Wayland session}/$display" ;;
esac
if [ ! -S "$display" ]; then
    echo "Wayland socket unavailable: $display. Run before changing XDG_RUNTIME_DIR." >&2
    exit 1
fi

mkdir -m 700 "$1"
export WAYLAND_DISPLAY="$display" XDG_RUNTIME_DIR="$1"
shift
exec "$@"
