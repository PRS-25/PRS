#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
JOBS=${JOBS:-$(command -v nproc >/dev/null 2>&1 && nproc || sysctl -n hw.ncpu 2>/dev/null || echo 4)}

run_make() {
    make -j"${JOBS}"
}

build_kissat() {
    echo "==> Building kissat"
    pushd "${ROOT_DIR}/third_party/kissat-sc24" >/dev/null
    chmod +x configure scripts/*
    ./configure --quiet
    run_make
    popd >/dev/null
}

build_m4ri() {
    echo "==> Building m4ri"
    pushd "${ROOT_DIR}/third_party/m4ri-20140914" >/dev/null
    mkdir -p install
    chmod +x configure
    ./configure --prefix="${PWD}/install" --enable-static --disable-shared
    run_make
    make install
    popd >/dev/null
}

build_yalsat() {
    echo "==> Building yalsat"
    pushd "${ROOT_DIR}/third_party/yalsat" >/dev/null
    chmod +x configure.sh mkconfig.sh
    ./configure.sh
    run_make
    popd >/dev/null
}

build_main() {
    echo "==> Building prs"
    rm -rf "${ROOT_DIR}/build"
    cmake -S "${ROOT_DIR}" -B "${ROOT_DIR}/build"
    cmake --build "${ROOT_DIR}/build" -j"${JOBS}"
}

build_kissat
build_m4ri
build_yalsat
build_main
