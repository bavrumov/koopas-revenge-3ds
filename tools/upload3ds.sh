#!/bin/sh
# Copies the build to the 3DS through ftpd and checks it.
#
#   tools/upload3ds.sh [file.3dsx]      (default: koopas_revenge_3ds.3dsx)
#
# The launcher entry is /3ds/koopas_revenge_3ds.3dsx; saves and the log live in
# /3ds/koopas_revenge_3ds/. The address (host:port, as ftpd shows it): KOOPA_FTP,
# or the first line of tools/.ftp (not tracked).
set -eu
cd "$(dirname "$0")/.."
HOST=${KOOPA_FTP:-$(head -n 1 tools/.ftp 2>/dev/null || true)}
[ -n "$HOST" ] || { echo "upload3ds: set KOOPA_FTP=host:port or write it to tools/.ftp" >&2; exit 1; }
LOCAL=${1:-koopas_revenge_3ds.3dsx}
REMOTE=/3ds/koopas_revenge_3ds.3dsx
URL=ftp://$HOST
[ -f "$LOCAL" ] || { echo "upload3ds: no $LOCAL" >&2; exit 1; }
curl -s --max-time 5 "$URL/3ds/" -l >/dev/null || { echo "upload3ds: ftpd does not answer at $HOST" >&2; exit 1; }
# ftpd appends instead of truncating: delete first ("*" ignores a missing file)
curl -s --max-time 20 -Q "*DELE $REMOTE" "$URL/" -o /dev/null
curl -s --max-time 300 -T "$LOCAL" "$URL$REMOTE"
tmp=$(mktemp)
curl -s --max-time 300 -o "$tmp" "$URL$REMOTE"
if cmp -s "$tmp" "$LOCAL"; then
    echo "uploaded $LOCAL -> $REMOTE ($(wc -c < "$LOCAL" | tr -d ' ') bytes, verified)"
else
    echo "upload3ds: the copy on the 3DS differs" >&2; rm -f "$tmp"; exit 1
fi
rm -f "$tmp"
