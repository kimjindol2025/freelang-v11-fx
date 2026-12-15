#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
: "${CGC_BIN:?point CGC_BIN to the current self-hosted compiler}"
build=$(mktemp -d)
trap 'rm -rf -- "$build"' EXIT

source="$repo/tests/optimizer/main.fl"
python3 "$repo/scripts/prepare-fx.py" "$source" "$build/input.fl"
"$CGC_BIN" "$build/input.fl" "$build/generated.c"
python3 - "$build/generated.c" <<'PY'
from pathlib import Path
import re
import sys

code = Path(sys.argv[1]).read_text()

def body(name):
    return re.search(rf"^FLValue {name}\([^\n]*\) \{{\n(.*?)^\}}", code, re.S | re.M)[1]

assert "fl_int(45)" in body("fold_result") and "fl_mul(" not in body("fold_result")
assert "fl_int(0)" in body("fold_zero") and "fl_sub(" not in body("fold_zero")
assert "fl_bool(true)" in body("fold_not") and "fl_not(" not in body("fold_not")
assert "fl_add(fl_int(9223372036854775806), fl_int(1))" in body("large_int")
assert "fl_add(" in body("runtime_octal") and "fl_int(010)" in body("runtime_octal")
assert "fl_div(" in body("runtime_divide")
assert "fl_mul(" in body("runtime_bad_multiply")
for name, value in (("vector_length", "fl_int(3)"), ("vector_index", "fl_int(24)"),
                    ("vector_absent", "fl_nil()")):
    assert value in body(name) and "fl_vec_from(" not in body(name)
assert "fl_vec_from(" in body("vector_bad_index") and 'get(' in body("vector_bad_index")

main = code.split("int main(int argc, char** argv)", 1)[1]
for name in ("choose_once", "square_small", "ignore_arg", "pure_constant"):
    assert re.search(rf'/\* FX inline \*/ [^\n]*?fl_push_frame_ln\("{name}"', main)
assert "FLValue __fl_inline_arg_1 = __fl_inline_arg_0" in main
assert "square_small(fl_int(100000000))" in main
assert "hide_when_bound(fl_bool(true))" in main
assert "__fl_wrap_from_value" in main
assert "fl_expect_arg(" in body("decrement")
assert "goto __fl_tco_repeat_tco" in body("repeat_tco")
assert "fl_vec_from(" in main
print("optimizer-c-output=PASS")
PY
cd "$build"
"$repo/fx" run "$source"
