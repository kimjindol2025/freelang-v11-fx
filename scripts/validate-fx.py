#!/usr/bin/env python3
"""Fast, source-level diagnostics for FX files.

This deliberately validates only lexical/syntactic invariants that must be
reported before CGC or gcc.  It is not a second FX parser.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path


PAIRS = {
    ")": "(",
    "]": "[",
    "}": "{",
}
OPENERS = set(PAIRS.values())


def error(path: str, line: int, col: int, message: str) -> None:
    print(f"[FX-ERR] {path}:{line}:{col}: {message}", file=sys.stderr)


def builtin_names():
    root = Path(__file__).resolve().parents[1]
    known = {
        "if", "cond", "do", "begin", "let", "defn", "define", "fn", "lambda",
        "loop", "recur", "while", "try", "catch", "finally", "throw", "and", "or",
        "not", "when", "unless", "case", "println", "print", "str", "set!", "atom",
        "deref", "reset!", "swap!", "get", "assoc", "push", "append", "map", "filter",
        "reduce", "doseq", "dotimes", "range", "list",
        "length", "count", "nth", "first", "last", "rest", "keys", "vals", "true", "false",
        "nil", "null", "identity", "inc", "dec", "list?", "json_keys", "to-string", "+", "-", "*", "/", "%", "=", "eq",
        "!=", "neq", "<", ">", "<=", ">=", "lt", "gt", "lte", "gte", "load",
        "record-get", "record-set", "__fx_type_hints",
    }
    try:
        runtime = (root / "runtime" / "runtime.h").read_text(encoding="utf-8")
        known.update(re.findall(r"\b(?:FLValue|void|bool|int)\s+([A-Za-z_]\w*)\s*\(", runtime))
        compiler = (root / "self" / "cgc-main.fl").read_text(encoding="utf-8")
        known.update(re.findall(r'\$op\s+"([^"\\]+)"', compiler))
        registry = compiler.split("(define cgc-fixed-stdlib", 1)[-1].split("(defn cgc-fixed-args", 1)[0]
        known.update(re.findall(r'^\s*\{?"([^"\\]+)"\s+\["\w+"\s+\d+\s+"[^"]*"\]', registry, re.M))
    except OSError:
        pass
    return known


def validate(path: str, source=None, emit=error, extra_names=()) -> int:
    if source is None:
        try:
            source = Path(path).read_text(encoding="utf-8")
        except OSError as exc:
            print(f"[FX-ERR] {path}: 파일을 읽을 수 없습니다: {exc}", file=sys.stderr)
            return 1

    stack: list[tuple[str, int, int]] = []
    tokens: list[tuple[str, int, int]] = []
    token = []
    token_line = token_col = 0
    line, col = 1, 0
    in_string = False
    escaped = False
    in_comment = False
    failures = 0

    def flush() -> None:
        nonlocal token
        if token:
            tokens.append(("".join(token), token_line, token_col))
            token = []

    for ch in source:
        col += 1
        if in_comment:
            if ch == "\n":
                in_comment = False
                line += 1
                col = 0
            continue
        if in_string:
            if escaped:
                escaped = False
            elif ch == "\\":
                escaped = True
            elif ch == '"':
                in_string = False
            elif ch == "\n":
                emit(path, line, col, "문자열 리터럴이 닫히지 않았습니다")
                failures += 1
                in_string = False
                line += 1
                col = 0
            continue
        if ch == ";":
            flush()
            in_comment = True
            continue
        if ch == '"':
            flush()
            tokens.append(('"', line, col))
            in_string = True
            continue
        if ch in OPENERS or ch in PAIRS:
            flush()
            tokens.append((ch, line, col))
            if ch in OPENERS:
                stack.append((ch, line, col))
            else:
                if not stack:
                    emit(path, line, col, f"여는 괄호 없이 '{ch}'가 닫혔습니다")
                    failures += 1
                elif stack[-1][0] != PAIRS[ch]:
                    opener, open_line, _ = stack[-1]
                    emit(path, line, col,
                          f"괄호가 맞지 않습니다: {opener} (line {open_line}) 뒤에 '{ch}'")
                    failures += 1
                    stack.pop()
                else:
                    stack.pop()
            continue
        if ch.isspace() or ch == ",":
            flush()
        else:
            if not token:
                token_line, token_col = line, col
            token.append(ch)
        if ch == "\n":
            line += 1
            col = 0

    flush()
    if in_string:
        emit(path, line, col, "문자열 리터럴이 닫히지 않았습니다")
        failures += 1
    for opener, open_line, open_col in reversed(stack):
        emit(path, open_line, open_col, f"'{opener}' 괄호가 닫히지 않았습니다")
        failures += 1

    # Catch syntax is intentionally small and unambiguous in FX:
    # (catch variable body).  In particular, a binding vector is not valid.
    for i, (value, tok_line, tok_col) in enumerate(tokens):
        if value != "catch":
            continue
        if i + 1 >= len(tokens):
            emit(path, tok_line, tok_col, "catch에 예외 변수와 본문이 필요합니다")
            failures += 1
            continue
        param, param_line, param_col = tokens[i + 1]
        if param in ("[", "]", "(", ")", "{", "}") or param.startswith("["):
            emit(path, param_line, param_col,
                  "잘못된 catch 형식입니다; (catch 변수 본문)을 사용하세요")
            failures += 1

    if failures:
        return 1

    # Inspect actual call heads. A nested loop resets the enclosing
    # lambda/defn boundary, and #(...) provides its own lambda boundary.
    frames: list[tuple[str, str | None, bool]] = []
    barriers = {"try", "case", "match"}
    owners = {"loop", "for", "defn", "fn", "lambda"} | barriers
    for i, (value, tok_line, tok_col) in enumerate(tokens):
        if value in OPENERS:
            if frames and frames[-1][:2] == ("(", None):
                frames[-1] = ("(", "", frames[-1][2])
            shorthand = value == "(" and i > 0 and tokens[i - 1] == ("#", tok_line, tok_col - 1)
            frames.append((value, None, shorthand))
        elif value in PAIRS:
            frames.pop()
        elif frames and frames[-1][:2] == ("(", None):
            if value == "recur":
                owner = next((head if head in owners else "fn" for _, head, short in reversed(frames)
                              if head in owners or short), None)
                if owner is None:
                    emit(path, tok_line, tok_col, "recur에는 이를 소유하는 loop, for 또는 defn이 필요합니다")
                    failures += 1
                elif owner in {"fn", "lambda"}:
                    emit(path, tok_line, tok_col,
                          "람다 자체 recur는 지원되지 않습니다. 람다 안에서 loop/recur를 사용하세요")
                    failures += 1
                elif owner in barriers:
                    emit(path, tok_line, tok_col,
                          f"{owner} 경계를 넘는 recur는 지원되지 않습니다. 블록 안에 loop를 선언하세요")
                    failures += 1
            frames[-1] = ("(", value, frames[-1][2])

    # Static function-head check.  The CGC used by older installations emits
    # unknown calls as C identifiers without a diagnostic, so catch the common
    # direct-call form here, before gcc sees generated C.
    known = builtin_names() | set(extra_names)
    for i, (value, tok_line, tok_col) in enumerate(tokens):
        if value != "defn" or i + 1 >= len(tokens):
            continue
        name = tokens[i + 1][0]
        if name not in {"(", ")", "[", "]", "{", "}"}:
            known.add(name.lstrip("$"))
    for i, (value, tok_line, tok_col) in enumerate(tokens[:-1]):
        if value != "(" or tokens[i + 1][0] in {"(", ")", "[", "]", "{", "}", '"'}:
            continue
        head, head_line, head_col = tokens[i + 1]
        if head.startswith("$") or head.lstrip("$") in known:
            continue
        # Keywords and map/array contents are not direct call heads here.
        emit(path, head_line, head_col, f"정의되지 않은 함수 '{head}'입니다")
        failures += 1

    return 1 if failures else 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("usage: validate-fx.py FILE", file=sys.stderr)
        sys.exit(2)
    sys.exit(validate(sys.argv[1]))
