#!/bin/sh
# Downloads the original movie, as published by Lambta, and checks it.
#   tools/fetch_swf.sh   ->  orig/sharekoopa1.swf
set -eu
cd "$(dirname "$0")/.."
URL=https://lambta.co/shareswfs/sharekoopa1.swf
SHA=99543a039b0ed716afd7c6c7ff29b53c7594ed8a60d24ce1aa434e7de63a7d6e
mkdir -p orig
[ -f orig/sharekoopa1.swf ] || curl -fsSL -o orig/sharekoopa1.swf "$URL"
echo "$SHA  orig/sharekoopa1.swf" | shasum -a 256 -c -
