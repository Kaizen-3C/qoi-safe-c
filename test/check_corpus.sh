#!/bin/sh
# Fail unless the generated corpus is exactly the pinned one: same file count, same per-file contents.
# The digest is sha256 over the sorted "sha256  relative/path" lines of every file under valid/ and hostile/.
# After an intended generator change, regenerate the pin with:  sh test/check_corpus.sh corpus --update
set -eu
dir=${1:-corpus}
pin=test/corpus.sha256
here=$(pwd)
count=$(cd "$dir" && find valid hostile -type f | wc -l | tr -d ' ')
digest=$(cd "$dir" && find valid hostile -type f | LC_ALL=C sort | xargs sha256sum | sha256sum | cut -d' ' -f1)
if [ "${2:-}" = "--update" ]; then
    echo "$count $digest" > "$here/$pin"; echo "corpus pin updated: $count files, $digest"; exit 0
fi
[ -s "$pin" ] || { echo "FAIL: $pin is missing"; exit 1; }
read -r want_count want_digest < "$pin"
if [ "$count" != "$want_count" ] || [ "$digest" != "$want_digest" ]; then
    echo "FAIL: generated corpus differs from the pinned one"
    echo "      got  $count files, $digest"
    echo "      want $want_count files, $want_digest"
    exit 1
fi
echo "corpus: $count files, matches the pinned digest ($pin)"
