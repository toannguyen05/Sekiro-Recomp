#!/usr/bin/env bash
# Merges the profile of a PGO=gen run (pulled by ios/windows/device-log.sh into ios/build/device/Sekiro.profraw) into
# ios/build/pgo/sekiro.profdata, which PGO=use builds read. Several .profraw files may be given (they are summed).
#   bash ios/tools/bench/pgo-merge.sh [profraw...]
set -euo pipefail
cd "$(dirname "$0")/../../.."
mkdir -p ios/build/pgo
[ $# -gt 0 ] || set -- ios/build/device/Sekiro.profraw
xcrun llvm-profdata merge -o ios/build/pgo/sekiro.profdata "$@"
xcrun llvm-profdata show ios/build/pgo/sekiro.profdata | tail -4
