# shellcheck shell=bash
# Sourced by the host-side scripts (deploy.sh, measure-timing.sh, qnx-build.sh,
# ci-local.sh), not run on its own. Callers set REPO first.
#
# Settings that belong to one setup (which Pi, which regulatory country, where
# the QNX SDP lives) are kept out of the repo, in a file of shell assignments:
# $WSA_LOCAL_ENV if set, otherwise local.env at the repo root, which git
# ignores. local.env.example lists the variables. A value in that file replaces
# the same variable from the environment, and CLI arguments win over
# both. A relative path is taken from the file's directory when it comes from
# the file, and from the current directory when it comes from the environment.

# Loads the settings file if there is one. A WSA_LOCAL_ENV naming a missing
# file is an error, but a missing default local.env isn't. Sets WSA_LOCAL_ENV_DIR
# to the file's directory (the repo root when there's no file), which
# wsa_local_path() resolves relative paths against. Path settings already in
# the environment are made absolute first, from the current directory, so only
# the file's own relative paths are taken from its directory.
wsa_load_local_env() {
    local file="${WSA_LOCAL_ENV:-$REPO/local.env}" var val
    for var in QNX_SDP_DIR QNX_CONFIG_DIR WSA_QNX_DEMO_EULA; do
        val="${!var:-}"
        case "$val" in
            ''|/*) ;;
            *) printf -v "$var" '%s/%s' "$PWD" "$val" ;;
        esac
    done
    WSA_LOCAL_ENV_DIR="$REPO"
    if [ -f "$file" ]; then
        WSA_LOCAL_ENV_DIR="$(cd "$(dirname "$file")" && pwd)"
        # shellcheck source=/dev/null
        . "$file"
    elif [ -n "${WSA_LOCAL_ENV:-}" ]; then
        echo "error: WSA_LOCAL_ENV=$WSA_LOCAL_ENV doesn't exist" >&2
        exit 1
    fi
}

# Prints a path from the settings file as an absolute path: a relative one is
# taken from the settings file's directory, so the file can sit next to it.
wsa_local_path() {
    case "$1" in
        ''|/*) printf '%s\n' "$1" ;;
        *)     printf '%s\n' "$WSA_LOCAL_ENV_DIR/$1" ;;
    esac
}

# Sets WSA_IFACE (default bcm0) and WSA_COUNTRY (may stay empty) for the app's
# "-i" and "-c", and checks both: they reach command lines on the Pi, so only
# plain names get through. Exits 2 with a message on a bad value.
wsa_app_settings() {
    WSA_IFACE="${WSA_IFACE:-bcm0}"
    WSA_COUNTRY="${WSA_COUNTRY:-}"
    # The app takes any name under 16 characters without '/', this is the
    # part of that with no characters a shell would treat specially.
    if ! [[ "$WSA_IFACE" =~ ^[A-Za-z0-9._-]{1,15}$ ]]; then
        echo "error: WSA_IFACE '$WSA_IFACE' isn't an interface name (up to 15 letters, digits, '.', '_' or '-')" >&2
        exit 2
    fi
    # The app's rule (regdomain_code_is_valid): two letters, or 00.
    if ! [[ -z "$WSA_COUNTRY" || "$WSA_COUNTRY" =~ ^([A-Za-z]{2}|00)$ ]]; then
        echo "error: WSA_COUNTRY '$WSA_COUNTRY' isn't a country code (two letters, or 00 for the world domain)" >&2
        exit 2
    fi
}

# Sets PI to the Pi's user@host: the argument if non-empty, else WSA_PI.
# Exits with a hint when neither is set.
wsa_require_pi() {
    PI="${1:-${WSA_PI:-}}"
    if [ -z "$PI" ]; then
        echo "error: no Pi given: pass user@host, or set WSA_PI in local.env (see local.env.example)" >&2
        exit 1
    fi
}
