#!/bin/sh
# Starts the exs package server in the Docker image. The packages built into
# the image (/seed) are copied into /repo where that file isn't there yet: a
# published version never changes, so nothing already in /repo is replaced.
# EXS_PKG_SEED=0 skips this (a repository with only what you publish).
# Extra arguments go to pkgserver.py (e.g. --port 9000).
set -e
if [ "${EXS_PKG_SEED:-1}" != 0 ]; then
    for f in /seed/*.pkg; do
        [ -e "$f" ] || continue
        [ -e "/repo/${f##*/}" ] || cp "$f" /repo/
    done
fi
exec python3 -u /app/pkgserver.py --repo /repo --bind 0.0.0.0 --port 8080 "$@"
