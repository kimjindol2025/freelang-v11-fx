#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
build=$(mktemp -d)
trap 'rm -rf -- "$build"' EXIT

"${CC:-cc}" -Wall -Wextra -Werror -fPIC -shared "$repo/tests/ffi/fixture.c" -o "$build/libfixture.so"
cd "$build"
FX_ENABLE_FFI=1 FX_FFI_FIXTURE="$build/libfixture.so" "$repo/fx" run "$repo/tests/ffi/main.fl"
FX_ENABLE_FFI=0 "$repo/fx" run "$repo/tests/ffi/disabled.fl"
