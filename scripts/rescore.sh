#!/usr/bin/env bash
# Re-score a -j capture with the analyzer's scoring (scripts/rescore.py).
#
# Usage:
#   scripts/rescore.sh [--country CC] capture.jsonl
#
# --country is only for a capture without a start line. The report goes to
# stdout, the build's output to stderr.
#
# On Linux it builds wsa_rescore in build/host-gcc-none (the directory
# host-test.sh gcc uses) and needs cmake, ninja, gcc and python3. On macOS it
# re-runs itself in the build image, as host-test.sh does (same overrides),
# with a capture outside the repo mounted read-only.
set -euo pipefail
# With CDPATH set, cd prints the folder it found, and $(cd ... && pwd) would hold two lines.
unset CDPATH

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

die() { echo "error: $*" >&2; exit 1; }
usage() { die "usage: scripts/rescore.sh [--country CC] capture.jsonl"; }

COUNTRY=()
case "${1:-}" in
    --country)
        [ $# -ge 2 ] || usage
        COUNTRY=(--country "$2")
        shift 2
        ;;
    -*) usage ;;
esac
[ $# -eq 1 ] || usage
{ [ -f "$1" ] && [ -r "$1" ]; } || die "can't read capture '$1'"
# The file itself is resolved, so a link to a file elsewhere mounts the target's folder.
# Each step resolves its folder physically, as the kernel follows the link: a logical
# cd turns "link/.." into the folder holding the link, not the target's parent.
physical() {
    local dir
    dir="$(cd -P -- "$(dirname -- "$1")" && pwd -P)" || die "can't resolve '$1'"
    printf '%s/%s\n' "$dir" "$(basename -- "$1")"
}
FILE="$(physical "$1")"
HOPS=0
while [ -L "$FILE" ]; do
    HOPS=$((HOPS + 1))
    [ "$HOPS" -le 40 ] || die "can't resolve capture '$1': more than 40 links"
    LINK="$(readlink -- "$FILE")"
    case "$LINK" in
        /*) FILE="$(physical "$LINK")" ;;
        *) FILE="$(physical "$(dirname -- "$FILE")/$LINK")" ;;
    esac
done
DIR="$(dirname -- "$FILE")"
CAPTURE="$FILE"

if [ "$(uname -s)" = Darwin ]; then
    MOUNTS=(-v "$REPO:/work")
    REAL_REPO="$(cd "$REPO" && pwd -P)"
    case "$CAPTURE" in
        "$REAL_REPO"/*) TARGET="/work/${CAPTURE#"$REAL_REPO"/}" ;;
        *)
            case "$DIR" in *:*) die "can't mount '$DIR': it has a colon" ;; esac
            MOUNTS+=(-v "$DIR:/capture:ro")
            TARGET="/capture/$(basename -- "$CAPTURE")"
            ;;
    esac
    # shellcheck source=scripts/build-container.sh
    . "$REPO/scripts/build-container.sh" >&2
    exec "$RUNTIME" run --rm "${PLATFORM[@]}" "${MOUNTS[@]}" -w /work "$IMAGE" \
        scripts/rescore.sh ${COUNTRY[@]+"${COUNTRY[@]}"} "$TARGET"
fi

BUILD="$REPO/build/host-gcc-none"
{
    cmake -S "$REPO" -B "$BUILD" -G Ninja \
          -DCMAKE_BUILD_TYPE=Debug \
          -DCMAKE_C_COMPILER=gcc \
          -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
          -DWSA_SANITIZE=none
    cmake --build "$BUILD" --target wsa_rescore
} >&2
exec python3 "$REPO/scripts/rescore.py" --tool "$BUILD/tests/wsa_rescore" \
    ${COUNTRY[@]+"${COUNTRY[@]}"} "$CAPTURE"
