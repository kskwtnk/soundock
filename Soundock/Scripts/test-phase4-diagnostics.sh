#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT_DIR=$(dirname -- "$SCRIPT_DIR")

PYTHONDONTWRITEBYTECODE=1 python3 -m unittest "$PROJECT_DIR/Tests/test_phase4_diagnostics.py"
