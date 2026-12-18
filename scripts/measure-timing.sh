#!/usr/bin/env bash
# Drive a timing capture on the Pi and analyze it locally.
#
# Usage: scripts/measure-timing.sh [user@host] [seconds_per_phase] [ncpu] [profile]
#        (defaults: WSA_PI from local.env, 600, 4, default)
#        profile: default (baseline, load) | followup (hr-idle, hr-load,
#                 hr-load-wpa14) | smoke (one unloaded phase with -j, for
#                 scripts/ci-local.sh) | json (json-idle, json-load, both
#                 with -j) -- see scripts/measure-remote.sh
#
# The app gets "-i WSA_IFACE" (default bcm0) and, if WSA_COUNTRY is set in
# local.env, "-c WSA_COUNTRY". Otherwise its built-in country default.
#
# Uses one multiplexed SSH connection, so an SSH password (if any) is asked
# once. sudo on the Pi is asked once at the start of the remote run.
# Results: build/measurements/<run>/ (+ summary.txt), or the directory
# named by MEASURE_LOCAL_DIR if set. Only this run's remote directory is
# fetched. With -j (profiles smoke, json), its *.jsonl (every nearby network's
# name and address) are deleted from the Pi once the fetch succeeded.
# Exits 1 when the remote capture failed, the fetch failed or no phase log came
# back, and 3 when only that delete failed. Whatever was captured is fetched first.
# With the capture's status unknown (it may still be running), the *.jsonl
# fetched are deleted but the warning stays.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=scripts/local-env.sh
. "$REPO/scripts/local-env.sh"
wsa_load_local_env
wsa_require_pi "${1:-}"
HOST="$PI"
wsa_app_settings
DUR="${2:-600}"
NCPU="${3:-4}"
PROFILE="${4:-default}"
# Every value here is pasted into the remote command line, so each is checked.
# No leading zero either: bash would read 08 as octal in the arithmetic below.
case "$DUR" in ''|*[!0-9]*|0?*) echo "error: seconds_per_phase '$DUR' isn't a whole number without a leading zero" >&2; exit 2 ;; esac
case "$NCPU" in ''|*[!0-9]*|0?*) echo "error: ncpu '$NCPU' isn't a whole number without a leading zero" >&2; exit 2 ;; esac
case "$PROFILE" in default) NPHASES=2 ;; followup) NPHASES=3 ;; smoke) NPHASES=1 ;; json) NPHASES=2 ;; *) echo "unknown profile $PROFILE" >&2; exit 2 ;; esac
CM=(-o ControlMaster=auto -o "ControlPath=$HOME/.ssh/cm-%C" -o ControlPersist=30m)

echo ">> Uploading measure-remote.sh to $HOST"
ssh "${CM[@]}" "$HOST" 'mkdir -p ~/bin ~/measure'   # ~/measure: the run's .out/.rc files below
scp -q "${CM[@]}" "$REPO/scripts/measure-remote.sh" "$HOST:bin/measure-remote.sh"

# Safety net: put wpa_supplicant back to its image default (10r) on any exit,
# including a Ctrl-C or ci-local.sh's watchdog, even if the remote script
# ended before its own restore ran. It gives up within about 15 s on a Pi that
# stopped answering, so it can't outlast the watchdog's grace period.
restore_wpa() {
    ssh "${CM[@]}" -o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=5 -o ServerAliveCountMax=2 \
        "$HOST" 'sudo -n slay -Q -f -P 10r wpa_supplicant-2.11 >/dev/null 2>&1; sudo -n pidin -p wpa_supplicant-2.11 | tail -1' \
        || echo "warning: could not verify wpa_supplicant priority -- check with: sudo pidin -p wpa_supplicant-2.11" >&2
}
LEFTOVER=""
report_leftover() {
    [ -z "$LEFTOVER" ] || echo "warning: ~/$LEFTOVER/*.jsonl is still on the Pi and holds every nearby network's name and address, delete it" >&2 || true
}
# The priority comes first: a failing warning must not stop it.
trap 'restore_wpa; report_leftover' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP

# The run's directory on the Pi is named here, so exactly this run is fetched.
RUN_ID="$(date +%Y%m%d-%H%M%S)-$$"
RUN="measure/$RUN_ID"
case "$PROFILE" in smoke|json) LEFTOVER="$RUN" ;; esac
echo ">> Running '$PROFILE' capture $RUN_ID: $NPHASES phases x ${DUR}s (about $(( (NPHASES * DUR + 30) / 60 )) min)"
# The remote "| tee" hides the script's exit status, so it's kept in a file.
# The remote output is kept in ~/measure/<run>.out to diagnose early exits.
ssh -t "${CM[@]}" "$HOST" "(WSA_IFACE=$WSA_IFACE WSA_COUNTRY=$WSA_COUNTRY WSA_RUN_ID=$RUN_ID sh ~/bin/measure-remote.sh $DUR $NCPU $PROFILE; echo \$? >~/$RUN.rc) 2>&1 | tee ~/$RUN.out" \
    || echo "warning: the SSH session for the capture exited with status $?, fetching anyway" >&2
# shellcheck disable=SC2029  # expanded on the client, by design
REMOTE_RC="$(ssh "${CM[@]}" "$HOST" "cat ~/$RUN.rc 2>/dev/null")" || REMOTE_RC=""

LOCAL="${MEASURE_LOCAL_DIR:-$REPO/build/measurements/$RUN_ID}"
mkdir -p "$LOCAL"
# tar over ssh: scp with a remote wildcard failed against the QNX sshd. The
# run's contents are unpacked straight into LOCAL, whatever it's called.
echo ">> Fetching $RUN -> $LOCAL"
# shellcheck disable=SC2029  # expanded on the client, by design
ssh "${CM[@]}" "$HOST" "cat ~/$RUN.out" >"$LOCAL/remote-output.txt" 2>/dev/null || true
# The run's path is expanded here, on the client, by design.
# shellcheck disable=SC2029
if ! ssh "${CM[@]}" "$HOST" "cd ~/'$RUN' && tar cf - ." | tar xf - -C "$LOCAL"; then
    echo "error: fetching ~/$RUN failed" >&2
    exit 1
fi
# A capture that may still be running can write more *.jsonl after the delete.
# shellcheck disable=SC2029
if [ -n "$LEFTOVER" ] && ssh "${CM[@]}" "$HOST" "rm -f ~/'$RUN'/*.jsonl" && [ -n "$REMOTE_RC" ]; then
    LEFTOVER=""
fi

# Phase logs in run order (by modification time).
LOGS=()
while IFS= read -r f; do LOGS+=("$f"); done < <(ls -1tr "$LOCAL"/*.log 2>/dev/null)
[ "${#LOGS[@]}" -gt 0 ] || { echo "error: no phase logs came back from ~/$RUN" >&2; exit 1; }
python3 "$REPO/scripts/analyze-timing.py" "${LOGS[@]}" | tee "$LOCAL/summary.txt"
echo ">> Summary: $LOCAL/summary.txt"
if [ "$REMOTE_RC" != 0 ]; then
    echo "error: the remote capture exited with status ${REMOTE_RC:-unknown} (see $LOCAL/remote-output.txt)" >&2
    exit 1
fi
[ -z "$LEFTOVER" ] || exit 3
