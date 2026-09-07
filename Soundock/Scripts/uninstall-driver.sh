#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
echo "uninstall-driver.sh now removes development components only." >&2
exec "$SCRIPT_DIR/uninstall-dev.sh" "$@"
