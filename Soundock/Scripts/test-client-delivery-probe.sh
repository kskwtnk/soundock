#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")
/usr/bin/python3 -m unittest "$PROJECT_DIR/Tests/test_client_delivery_probe_analyzer.py"
/bin/sh "$SCRIPT_DIR/build-client-delivery-probe.sh" >/dev/null
