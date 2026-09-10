#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

python3 -m unittest "$PROJECT_DIR/Tests/test_process_stem_analyzer.py"
/bin/sh "$SCRIPT_DIR/build-process-stem-probe.sh"
