# SPDX-License-Identifier: BSL-1.0
#
# What the scripts share that install the build and check it on a machine. Sourced, with ROOT set.

BUILD_DIR=${BUILD_DIR:-$ROOT/build}
# Gives up after a minute if the other side has fallen asleep.
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15 -o ServerAliveCountMax=4)

# take_build DIR: copies everything that is installed or runs on a machine to DIR: the staging
# directory to DIR/stage, the tools and scripts to DIR/tools. Two live tests that rebuild at the same
# time would collide in the build directory, so building and copying hold a lock, and everything
# after that uses the copy. If VSPK_SNAPSHOT names such a directory, that one is copied and nothing is
# built (tests/acceptance.sh).
take_build() {
    mkdir -p "$1" || return 1
    if [ -n "${VSPK_SNAPSHOT:-}" ]; then
        cp -R "$VSPK_SNAPSHOT/" "$1"
    else
        /usr/bin/lockf -k "$BUILD_DIR/.live-lock" /bin/bash -c '
            set -e
            cmake --build "$1" --target stage vspk-tone vspk-testapp vspk-load vspk-broker-next vspk-watch \
                vspk-daemon-stats vspk-witness vspk-example-sofa \
                vspk-convolver-bench > /dev/null
            mkdir -p "$3/tools"
            cp -R "$1/stage" "$3/stage"
            cp "$1"/tests/vspk-{tone,testapp,load,broker-next,watch,daemon-stats,witness} "$2"/tests/*.py \
                "$2"/tests/{checks-lib,router-lib}.sh "$2"/tests/*-checks.sh "$3/tools"
            cp "$1/dsp/tests/vspk-convolver-bench" "$3/tools"
            "$1/dsp/tests/vspk-example-sofa" > "$3/tools/example.sofa"
            ' take_build "$BUILD_DIR" "$ROOT" "$1"
    fi || return 1
    export STAGE_DIR=$1/stage
}
