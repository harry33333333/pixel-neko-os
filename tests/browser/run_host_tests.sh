#!/bin/sh
# Runs the host-side Phase B unit tests (cookie/cache/storage/security/url).
set -e
cd "$(dirname "$0")/../.."
make -C tests/browser run
