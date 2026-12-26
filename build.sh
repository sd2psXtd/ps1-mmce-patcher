#!/bin/sh
# Builds in a container: ./build.sh [MAKE TARGETS], default: everything with its tests.
# ps1-mmce and ps1-exe-loader are the checkouts beside this one (or SDK_ROOT, LOADER_ROOT).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SDK_ROOT=$(CDPATH= cd -- "${SDK_ROOT:-$ROOT/../ps1-mmce}" && pwd)
LOADER_ROOT=$(CDPATH= cd -- "${LOADER_ROOT:-$ROOT/../ps1-exe-loader}" && pwd)
IMAGE=${IMAGE:-mmce-game-patcher-builder}
docker build -q -t "$IMAGE" - < "$ROOT/Dockerfile" > /dev/null
if [ "$#" -eq 0 ]; then set -- all test check; fi
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$ROOT:/work/patcher" \
    -v "$SDK_ROOT:/work/ps1-mmce:ro" -v "$LOADER_ROOT:/work/ps1-exe-loader:ro" -w /work/patcher "$IMAGE" make "$@"
