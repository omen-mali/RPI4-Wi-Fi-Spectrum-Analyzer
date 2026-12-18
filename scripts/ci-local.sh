#!/usr/bin/env bash
# The hardware half of CI, run locally: build the QNX binary, run a short
# smoke test on the Pi, and post the results as commit statuses on HEAD.
#
# Usage:
#   scripts/ci-local.sh [--no-pi] [--pi user@host] [--seconds N] [--release] [--dry-run]
#     --no-pi       build only, and post nothing for pi/smoke
#     --pi HOST     the Pi as user@host (default: WSA_PI from local.env)
#     --seconds N   length of the smoke run, at least 10 (default: 60)
#     --release     when HEAD is a pushed vX.Y.Z tag and X.Y.Z is the built
#                   project(VERSION), attach the QNX binary to that GitHub
#                   Release, with its CHANGELOG.md section as notes (they
#                   replace an existing release's notes).
#                   The QNX non-commercial license allows handing out binaries
#                   only as demonstrations whose users accept the license's
#                   demonstration EULA (Exhibit B), so the EULA text is
#                   attached too: set WSA_QNX_DEMO_EULA in local.env to a file
#                   holding it (see README, "License").
#     --dry-run     build and run everything, but post no statuses and publish
#                   nothing: print what would be posted, and leave the release
#                   assets and notes in build/ci/<sha>/. The commit and tag
#                   don't have to be on GitHub, and gh needn't be logged in.
#
# Statuses (context: meaning):
#   qnx/build  scripts/qnx-build.sh clean succeeded, the description gives the
#              binary's size and the warning count
#   pi/smoke   the app ran on the Pi and passed scripts/smoke-check.py with
#              the limits in scripts/ci-thresholds.env. "error" means the Pi
#              couldn't be reached, or the run timed out or didn't come back
#              complete, not that the app failed.
#
# Exit status:
#   0    every check passed, or the Pi was unreachable (pi/smoke=error)
#        without --release
#   1    a check failed, the Pi run timed out or came back incomplete, a
#        status couldn't be posted, or the Pi's raw -j capture couldn't be
#        deleted (the verdict is still posted, and no release is published)
#   130  interrupted (INT, TERM or HUP)
#   gh's own status when publishing the release fails
#
# Run it from a clean checkout of a commit that's on GitHub: the statuses are
# posted on HEAD's SHA, with your existing gh login. You type the SSH and sudo
# passwords for the Pi when they're asked for. The full report goes to
# build/ci/<sha>/, which isn't committed. Setup-specific settings (the Pi,
# the country, the SDP location) come from local.env, see local.env.example.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=scripts/ci-thresholds.env
. "$REPO/scripts/ci-thresholds.env"
# shellcheck source=scripts/local-env.sh
. "$REPO/scripts/local-env.sh"
# Loaded from the caller's directory, so relative paths there mean what they said.
wsa_load_local_env
cd "$REPO"

PI_ARG=""
RUN_SECS=60
NO_PI=0
RELEASE=0
DRY_RUN=0
BIN=build/qnx/wifi_spectrum_analyzer
CM=(-o ControlMaster=auto -o "ControlPath=$HOME/.ssh/cm-%C" -o ControlPersist=30m)

die() { echo "error: $*" >&2; exit 1; }
# Prints this file's header comment as the --help text.
usage() { sed -n '2,/^set -euo/{/^set -euo/d;s/^# \{0,1\}//;p;}' "$0"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --no-pi)   NO_PI=1 ;;
        --pi)      [ $# -ge 2 ] || die "--pi needs user@host"; PI_ARG="$2"; shift ;;
        --seconds) [ $# -ge 2 ] || die "--seconds needs a number"; RUN_SECS="$2"; shift ;;
        --release) RELEASE=1 ;;
        --dry-run) DRY_RUN=1 ;;
        -h|--help) usage; exit 0 ;;
        *)         die "unknown option '$1' (see --help)" ;;
    esac
    shift
done
# No leading zero: bash would read 018 as octal in the watchdog's arithmetic.
case "$RUN_SECS" in ''|*[!0-9]*|0?*) die "--seconds must be a whole number without a leading zero" ;; esac
[ "$RUN_SECS" -ge 10 ] || die "--seconds must be at least 10"
[ "$NO_PI" = 1 ] || wsa_require_pi "$PI_ARG"

# --- Refuse to run when the statuses couldn't describe HEAD --------------------
# Untracked files are allowed outside the build inputs. Inside them, one could
# be built (a header on the include path) without being in the commit, even
# if git ignores it.
# A dry run posts nothing, so what GitHub has only warrants a warning there.
github_needs() {  # message
    if [ "$DRY_RUN" = 1 ]; then
        echo "warning (dry run): $1" >&2
    else
        die "$1"
    fi
}
[ -z "$(git status --porcelain --untracked-files=no)" ] \
    || die "uncommitted changes: commit or stash first (statuses are posted on HEAD's SHA)"
UNTRACKED="$(git ls-files --others -- CMakeLists.txt PreLoad.cmake cmake src include docker)"
[ -z "$UNTRACKED" ] || die "untracked build input ${UNTRACKED//$'\n'/, }: commit or remove it first"
gh auth status >/dev/null 2>&1 || github_needs "gh isn't logged in: run 'gh auth login'"
SHA="$(git rev-parse HEAD)"
[ -n "$(git branch -r --contains "$SHA" 2>/dev/null)" ] \
    || github_needs "push this commit first: GitHub has no commit to attach a status to"

# SLUG is only used to post, which a dry run doesn't do.
SLUG="$(gh repo view --json nameWithOwner -q .nameWithOwner 2>/dev/null)" \
    || github_needs "gh can't find this repo on GitHub ('gh repo view' failed)"
[ "$DRY_RUN" = 0 ] || echo ">> Dry run: nothing is posted or published"
OUT="$REPO/build/ci/$SHA"
mkdir -p "$OUT"
: >"$OUT/statuses.txt"
# Only this run's Pi capture and verdict may be in the report: an earlier
# run's for the same SHA go first, whichever way this run ends.
rm -rf "$OUT/pi" "$OUT/deploy.txt" "$OUT/smoke.json" "$OUT/smoke-verdict.txt"

# The tag is checked before anything is built, so a bad tag fails fast. That
# it names the built version can only be checked after the build.
if [ "$RELEASE" = 1 ]; then
    TAG="$(git describe --exact-match --tags HEAD 2>/dev/null)" \
        || die "--release: HEAD isn't a tag"
    [[ "$TAG" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "--release: tag $TAG isn't vX.Y.Z"
    # The peeled "^{}" line (annotated tags) sorts last. A lightweight tag has only one.
    # An unreachable origin leaves REMOTE_SHA empty, which github_needs judges.
    REMOTE_SHA="$(git ls-remote origin "refs/tags/$TAG" "refs/tags/$TAG^{}" 2>/dev/null | tail -1 | cut -f1 || true)"
    [ "$REMOTE_SHA" = "$SHA" ] || github_needs "--release: push tag $TAG first (GitHub doesn't have it on this commit)"
    NOTES="$OUT/release-notes.md"
    [ -f CHANGELOG.md ] || die "--release: CHANGELOG.md not found"
    # The section runs to the next "## " heading, without link definitions ("[x]: url").
    awk -v h="## [${TAG#v}]" 'index($0, h) == 1 {f = 1; next} f && /^## / {exit} f && /^\[[^]]*\]: / {next} f' \
        CHANGELOG.md >"$NOTES"
    grep -q '[^[:space:]]' "$NOTES" || die "--release: CHANGELOG.md has no '## [${TAG#v}]' section"
    EULA="$(wsa_local_path "${WSA_QNX_DEMO_EULA:-}")"
    [ -n "$EULA" ] || die "--release: set WSA_QNX_DEMO_EULA in local.env to the QNX demonstration EULA text (see README, \"License\")"
    [ -s "$EULA" ] || die "--release: WSA_QNX_DEMO_EULA=$EULA is missing or empty"
    ASSET_NAME="wifi_spectrum_analyzer-$TAG-qnx800-aarch64le"
    cat >>"$NOTES" <<NOTICE

---

**About the binary.** \`$ASSET_NAME\` was built with the QNX SDP 8.0 under a
non-commercial QNX license. It's a demonstration build for non-commercial evaluation
only, and using it means accepting the QNX demonstration EULA attached to this release
(\`QNX-DEMO-EULA.txt\`). It needs a QNX Neutrino 8.0 target, which is licensed
separately. The source code is under the Apache License 2.0, however, the QNX software
it is built with and runs on isn't.
NOTICE
fi

# --- Statuses ---------------------------------------------------------------
PENDING=" "
POST_FAILED=0
WATCHDOG=""
CHILD=""

# Posts one commit status, or in a dry run only prints it, and records it in
# statuses.txt. A post GitHub rejected is recorded with "(not posted)" and
# counted in POST_FAILED, which makes the run exit 1. PENDING lists contexts
# left pending, for on_exit to close. A final state takes its context off
# even when the post failed, so on_exit doesn't report it as interrupted.
post() {  # context state description
    local desc="${3//$HOME/~}" note=""
    desc="${desc:0:140}"
    if [ "$DRY_RUN" = 1 ]; then
        echo ">> [dry run, not posted] $1: $2 ($desc)"
    elif gh api -X POST "repos/$SLUG/statuses/$SHA" -f state="$2" -f context="$1" \
            -f description="$desc" >/dev/null; then
        echo ">> $1: $2 ($desc)"
    else
        echo "warning: couldn't post $1=$2 ($desc)" >&2
        POST_FAILED=$((POST_FAILED + 1))
        note=" (not posted)"
        [ "$2" != pending ] || return 0
    fi
    printf '%s\t%s\t%s%s\n' "$1" "$2" "$desc" "$note" >>"$OUT/statuses.txt"
    if [ "$2" = pending ]; then
        PENDING="$PENDING$1 "
    else
        PENDING="${PENDING// $1 / }"
    fi
}

# Sends a signal (default TERM) to a process and its direct children,
# ignoring any that are gone. The children are listed first, so they're found
# even if the parent exits at once. The parent is signalled first, so a
# script that traps the signal exits from its trap instead of carrying on
# when its foreground child dies.
kill_tree() {  # pid [signal]
    local kids
    kids="$(pgrep -P "$1" 2>/dev/null || true)"
    kill "-${2:-TERM}" "$1" 2>/dev/null || true
    # shellcheck disable=SC2086  # one pid per word
    [ -z "$kids" ] || kill "-${2:-TERM}" $kids 2>/dev/null || true
}

# Stops a running Pi command and its watchdog, closes any status still pending
# as "error", and turns a clean exit into 1 when a status wasn't delivered.
on_exit() {
    local rc=$?
    [ -z "$CHILD" ] || kill_tree "$CHILD"
    [ -z "$WATCHDOG" ] || kill_tree "$WATCHDOG"
    local ctx
    for ctx in $PENDING; do
        post "$ctx" error "ci-local interrupted"
    done
    if [ "$POST_FAILED" -gt 0 ]; then
        echo "error: $POST_FAILED status(es) not posted; GitHub doesn't show this run's result" >&2
        [ "$rc" != 0 ] || rc=1
    fi
    echo ">> Report: $OUT"
    exit "$rc"
}
trap on_exit EXIT
trap 'exit 130' INT TERM HUP

# Runs a command with a time limit, and returns 124 if the limit stopped it.
# macOS has no timeout(1), so a background watchdog sends TERM to the command
# and its children at the limit, and KILL if they're still there
# TIMEOUT_GRACE seconds later (the TERM lets measure-timing.sh restore
# wpa_supplicant's priority first). Its stdin is passed on explicitly: a
# background job's stdin is otherwise /dev/null, and the SSH and sudo
# password prompts need the terminal.
TIMEOUT_GRACE=30
run_with_timeout() {  # seconds command...
    local secs="$1" pid rc=0
    shift
    rm -f "$OUT/.timed-out"
    "$@" 0<&0 &
    pid=$!
    CHILD=$pid
    # Killing the watchdog's sleep below stops it before it marks or signals.
    ( sleep "$secs" || exit
      touch "$OUT/.timed-out"
      kill_tree "$pid"
      sleep "$TIMEOUT_GRACE" || exit
      kill_tree "$pid" KILL ) 2>/dev/null &
    WATCHDOG=$!
    wait "$pid" || rc=$?
    CHILD=""
    kill_tree "$WATCHDOG"
    wait "$WATCHDOG" 2>/dev/null || true
    WATCHDOG=""
    # A command that finished on its own at the limit isn't a timeout: only a
    # signal death (status above 128) after the marker is.
    if [ -e "$OUT/.timed-out" ] && [ "$rc" -gt 128 ]; then
        rm -f "$OUT/.timed-out"
        return 124
    fi
    rm -f "$OUT/.timed-out"
    return "$rc"
}

# --- qnx/build --------------------------------------------------------------
post qnx/build pending "building"
echo ">> scripts/qnx-build.sh clean (output: $OUT/qnx-build.txt)"
if scripts/qnx-build.sh clean >"$OUT/qnx-build.txt" 2>&1; then
    size="$(wc -c <"$BIN" | tr -d ' ')"
    warnings="$(grep -c 'warning:' "$OUT/qnx-build.txt" || true)"
    post qnx/build success "$size bytes, $warnings warnings"
    if [ "$RELEASE" = 1 ]; then
        built="$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' build/qnx/CMakeCache.txt)"
        [ "$built" = "${TAG#v}" ] \
            || die "--release: tag $TAG but the build is version ${built:-unknown} (project(VERSION) in CMakeLists.txt)"
    fi
else
    tail -20 "$OUT/qnx-build.txt" >&2
    err="$(grep -i 'error' "$OUT/qnx-build.txt" | tail -1 || true)"
    post qnx/build failure "${err:-scripts/qnx-build.sh failed}"
    exit 1
fi

# --- pi/smoke ---------------------------------------------------------------
SMOKE=skipped
RAW_LEFT=0
if [ "$NO_PI" = 0 ]; then
    post pi/smoke pending "running on the Pi"
    if ! ssh -o BatchMode=no -o ConnectTimeout=5 "${CM[@]}" "$PI" true; then
        post pi/smoke error "Pi unreachable"
        # Not a failed build, unless a release that needs the smoke run was asked for.
        [ "$RELEASE" = 0 ] || die "--release: the Pi was unreachable, not publishing (use --no-pi to release without the smoke run)"
        exit 0
    fi
    if ! scripts/deploy.sh "$PI" 2>&1 | tee "$OUT/deploy.txt"; then
        post pi/smoke failure "deploy.sh failed"
        exit 1
    fi
    # measure-timing.sh restores wpa_supplicant's priority itself, also when
    # the watchdog stops it.
    limit=$((RUN_SECS + CI_PI_OVERHEAD))
    rc=0
    run_with_timeout "$limit" \
        env MEASURE_LOCAL_DIR="$OUT/pi" scripts/measure-timing.sh "$PI" "$RUN_SECS" 0 smoke || rc=$?
    if [ "$rc" = 124 ]; then
        post pi/smoke error "Pi run timed out after ${limit}s"
        exit 1
    elif [ "$rc" != 0 ] && [ "$rc" != 3 ]; then
        post pi/smoke error "Pi run failed (exit $rc), see $OUT/pi"
        exit 1
    fi
    verdict="$(python3 scripts/smoke-check.py --seconds "$RUN_SECS" --p99-max-ms "$CI_WAKE_P99_MAX_MS" \
        --min-aps "$CI_MIN_APS" --json-out "$OUT/smoke.json" --jsonl "$OUT/pi/smoke.jsonl" \
        --min-widths "$CI_MIN_WIDTHS" --width-fails-max "$CI_WIDTH_FAILS_MAX" "$OUT/pi/smoke.log")" || true
    echo "$verdict" >"$OUT/smoke-verdict.txt"
    case "$verdict" in
        "PASS "*) post pi/smoke success "${verdict#PASS }"; SMOKE=success ;;
        *)        post pi/smoke failure "${verdict#FAIL }"; SMOKE=failure ;;
    esac
    if [ "$rc" = 3 ]; then
        echo "warning: the raw -j capture is still on the Pi (~/measure), delete it" >&2
        RAW_LEFT=1
    fi
fi

# --- release ----------------------------------------------------------------
if [ "$RELEASE" = 1 ]; then
    # Only a binary that passed on the Pi is published (--no-pi skips the check).
    [ "$NO_PI" = 1 ] || [ "$SMOKE" = success ] || die "--release: pi/smoke didn't pass ($SMOKE), not publishing"
    [ "$RAW_LEFT" = 0 ] || die "--release: the raw -j capture is still on the Pi, not publishing"
    ASSET="$OUT/$ASSET_NAME"
    EULA_ASSET="$OUT/QNX-DEMO-EULA.txt"
    cp "$BIN" "$ASSET"
    cp "$EULA" "$EULA_ASSET"
    if [ "$DRY_RUN" = 1 ]; then
        echo ">> [dry run, not published] would run, for a new release:"
        echo "     gh release create $TAG $ASSET_NAME QNX-DEMO-EULA.txt --verify-tag --title $TAG --notes-file release-notes.md"
        echo "   or, if the release exists:"
        echo "     gh release edit $TAG --notes-file release-notes.md"
        echo "     gh release upload $TAG $ASSET_NAME QNX-DEMO-EULA.txt --clobber"
        echo ">> Assets and notes: $OUT"
    elif gh release view "$TAG" >/dev/null 2>&1; then
        gh release edit "$TAG" --notes-file "$NOTES" >/dev/null
        gh release upload "$TAG" "$ASSET" "$EULA_ASSET" --clobber
    else
        gh release create "$TAG" "$ASSET" "$EULA_ASSET" --verify-tag --title "$TAG" \
            --notes-file "$NOTES"
    fi
    [ "$DRY_RUN" = 1 ] || echo ">> Released $TAG: $ASSET_NAME and QNX-DEMO-EULA.txt"
fi

[ "$SMOKE" != failure ] && [ "$RAW_LEFT" = 0 ]
