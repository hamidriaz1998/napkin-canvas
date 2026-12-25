#!/bin/sh
set -eu
cd "$(dirname "$0")/.."

prefix=${PREFIX:-"$HOME/.local"}
bin="$prefix/bin/napkin"
desktop="$prefix/share/applications/napkin-canvas.desktop"
icon="$prefix/share/icons/hicolor/scalable/apps/napkin-canvas.svg"

if [ "${1:-}" = "--uninstall" ]; then
	rm -f "$bin" "$desktop" "$icon"
	exit 0
fi
if [ "$#" -ne 0 ]; then
	echo "usage: PREFIX=/path scripts/install-linux.sh [--uninstall]" >&2
	exit 2
fi
if [ ! -x target/release/napkin ]; then
	echo "error: target/release/napkin is not built; run scripts/build.sh first" >&2
	exit 1
fi
mkdir -p "$(dirname "$bin")" "$(dirname "$desktop")" "$(dirname "$icon")"
install -m 0755 target/release/napkin "$bin"
install -m 0644 packaging/linux/napkin-canvas.desktop "$desktop"
install -m 0644 packaging/macos/icon.svg "$icon"
echo "Installed Napkin Canvas under $prefix"
