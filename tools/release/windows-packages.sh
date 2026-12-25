#!/bin/sh
# What Ubuntu 24.04 needs to build bludcord-av for Windows with llvm-mingw: run as root.
set -eu
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends \
    build-essential meson ninja-build nasm pkg-config curl ca-certificates unzip xz-utils perl python3 >/dev/null
