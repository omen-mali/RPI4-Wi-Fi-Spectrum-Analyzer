# shellcheck shell=bash
# Sourced on macOS by host-test.sh and rescore.sh, not run on its own: the
# linux/amd64 build image (docker/Containerfile) that runs host binaries.
#
# Expects REPO (the repo root) and die(), and reads CONTAINER_RUNTIME and
# QNX_BUILD_IMAGE (see host-test.sh). Sets IMAGE, RUNTIME and PLATFORM (an
# array of the runtime's platform flags), starts Apple's container service if
# it's down, and builds IMAGE when it's missing or predates the host compilers
# and clang's sanitizer runtimes.

IMAGE="${QNX_BUILD_IMAGE:-qnx800-build:latest}"
RUNTIME="${CONTAINER_RUNTIME:-}"
if [ -z "$RUNTIME" ]; then
    if command -v container >/dev/null 2>&1; then
        RUNTIME=container
    elif command -v docker >/dev/null 2>&1; then
        RUNTIME=docker
    else
        die "neither Apple 'container' nor 'docker' found"
    fi
fi
case "$RUNTIME" in
    container)
        PLATFORM=(--arch amd64)
        container system status >/dev/null 2>&1 || container system start
        ;;
    docker) PLATFORM=(--platform linux/amd64) ;;
    *) die "unsupported CONTAINER_RUNTIME '$RUNTIME'" ;;
esac
# The probe is single-quoted so it expands inside the container, not here.
# shellcheck disable=SC2016
if ! "$RUNTIME" run --rm "${PLATFORM[@]}" "$IMAGE" sh -c \
        'command -v gcc && command -v clang &&
         test -e "$(clang -print-resource-dir)/lib/linux/libclang_rt.tsan-x86_64.a"' \
        >/dev/null 2>&1; then
    echo ">> Building $IMAGE with $RUNTIME (linux/amd64)"
    "$RUNTIME" build "${PLATFORM[@]}" -t "$IMAGE" \
        -f "$REPO/docker/Containerfile" "$REPO/docker"
fi
