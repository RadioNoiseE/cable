#!/bin/sh

set -eu

self=${0##*/}
game="${WINEPREFIX:-$HOME/.wine}/drive_c/Games/japan"

update() {
    akdl "$game"
}

launch() {
    if [ ! -f "$game/Arknights.exe" ]; then
        echo "$self: no game in $game, run '$self update' first" >&2
        exit 1
    fi
    cd "$game"
    exec env -u DISPLAY WINEDLLOVERRIDES='d3d11,dxgi=n,b' wine ./Arknights.exe
}

case "${1:-launch}" in
    launch) launch;;
    update) update;;
    *)
        echo "usage: $self [launch | update]" >&2
        exit 2
        ;;
esac
