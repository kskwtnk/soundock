#!/bin/sh
set -eu

echo "install-driver.sh no longer installs Debug artifacts into production paths." >&2
echo "Run Scripts/build-local.sh, then use Scripts/install-dev.sh with the generated Soundock Dev artifacts." >&2
exit 64
