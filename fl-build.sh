#!/bin/bash
# fl-build — FreeLang 네이티브 빌드 스크립트
# 사용법: fl-build.sh <input.fl> [output-binary]
#         fl-build.sh clean all  (새 디렉터리에서 셀프호스트 빌드 검증)
# 결과:   Node.js 없는 단일 ELF 바이너리

set -e

# 심링크 지원: 실제 스크립트 위치 해석
SCRIPT_REAL="$(readlink -f "$0")"
SCRIPT_DIR="$(cd "$(dirname "$SCRIPT_REAL")" && pwd)"
RUNTIME_DIR="$SCRIPT_DIR/runtime"

# CGC 경로: 환경변수 → 로컬 후보 → 구 경로. 없으면 즉시 실패.
if [ -z "${CGC_BIN:-}" ]; then
  for candidate in \
    "$SCRIPT_DIR/../freelang-afj/bin/cgc-bin" \
    "/home/kim/kim/platform/freelang-afj/bin/cgc-bin" \
    "/home/kimjin/freelang-v11/bin/cgc-bin"
  do
    if [ -x "$candidate" ]; then
      CGC_BIN="$candidate"
      break
    fi
  done
fi
if [ -z "${CGC_BIN:-}" ] || [ ! -x "$CGC_BIN" ]; then
  echo "❌ cgc-bin 없음. CGC_BIN=/path/to/cgc-bin 을 지정하세요." >&2
  exit 1
fi

if [ "$#" = 2 ] && [ "$1" = clean ] && [ "$2" = all ]; then
  VERIFY_TMP="$(mktemp -d "${TMPDIR:-/tmp}/fl-verify.XXXXXX")"
  trap 'rm -f -- "$VERIFY_TMP/cgc-bin"; rmdir -- "$VERIFY_TMP"' EXIT
  CGC_BIN="$CGC_BIN" bash "$SCRIPT_REAL" "$SCRIPT_DIR/self/cgc-main.fl" "$VERIFY_TMP/cgc-bin"
  CGC_BIN="$VERIFY_TMP/cgc-bin" bash "$SCRIPT_DIR/verify-fixpoint.sh"
  exit 0
fi

# --no-net 플래그: openssl/curl 없이 stub으로 빌드
NO_NET=0
CHECK_ONLY=0
ARGS=()
for arg in "$@"; do
  case "$arg" in
    --no-net) NO_NET=1 ;;
    --check) CHECK_ONLY=1 ;;
    *) ARGS+=("$arg") ;;
  esac
done

FL_INPUT="${ARGS[0]}"
if [ -z "$FL_INPUT" ]; then
  echo "사용법: $0 <input.fl> [output-name] [--no-net] [--check]"
  echo "        $0 clean all"
  exit 1
fi

FL_BASE="$(basename "$FL_INPUT")"
case "$FL_BASE" in
  *.fl|*.fx) FL_BASE="${FL_BASE%.*}" ;;
esac
OUTPUT="${ARGS[1]:-$FL_BASE}"
if [ "$CHECK_ONLY" = 0 ] && [ "$FL_INPUT" -ef "$OUTPUT" ]; then
  echo "❌ 출력 경로가 소스 파일과 같습니다: $OUTPUT" >&2
  exit 1
fi
BUILD_TMP="$(mktemp -d "${TMPDIR:-/tmp}/fl-build.XXXXXX")"
C_FILE="$BUILD_TMP/generated.c"
PREPROCESSED="$BUILD_TMP/preprocessed.fl"
GCC_LOG="$BUILD_TMP/gcc.log"
trap 'rm -f -- "$C_FILE" "$PREPROCESSED" "$GCC_LOG"; rmdir -- "$BUILD_TMP"' EXIT

echo "🔨 FreeLang 네이티브 빌드"
echo "   입력: $FL_INPUT"
echo "   출력: $OUTPUT"
echo ""

# ─── 1. 모듈 해석 및 load 인라인 ──────────────────────────────────
PREPARE_ARGS=()
if [ "${FX_TEST_MODE:-0}" = 1 ]; then
  PREPARE_ARGS=(--test)
fi
if ! python3 "$SCRIPT_DIR/scripts/prepare-fx.py" "$FL_INPUT" "$PREPROCESSED" "${PREPARE_ARGS[@]}"; then
  exit 1
fi
echo "[fl-build] 전처리 완료"

# ─── 2. 사전 검사 ────────────────────────────────────────────────
echo "🔍 FX 구문 검사..."
if ! python3 "$SCRIPT_DIR/scripts/validate-fx.py" "$PREPROCESSED"; then
  echo "❌ FX 구문 검사 실패 — C/gcc 컴파일을 중단합니다." >&2
  exit 1
fi

if [ -z "${CHECK_PARENS:-}" ]; then
  for candidate in \
    "$SCRIPT_DIR/../freelang-v11/scripts/check-parens.py" \
    "/home/kim/kim/platform/freelang-v11/scripts/check-parens.py" \
    "/home/kimjin/freelang-v11/scripts/check-parens.py"
  do
    if [ -f "$candidate" ]; then
      CHECK_PARENS="$candidate"
      break
    fi
  done
fi
if [ -n "${CHECK_PARENS:-}" ] && [ -f "$CHECK_PARENS" ]; then
  echo "🔍 괄호/브래킷 검사..."
  if ! python3 "$CHECK_PARENS" "$PREPROCESSED" 2>&1; then
    echo "❌ 사전 검사 실패 — 컴파일 중단"
    exit 1
  fi
fi

# ─── 3. cgc-bin: FL → C ──────────────────────────────────────────
echo "⚙️  FL → C 컴파일..."
if ! COMPILE_OUT=$("$CGC_BIN" "$PREPROCESSED" "$C_FILE" 2>&1); then
  printf '%s\n' "$COMPILE_OUT" >&2
  exit 1
fi
echo "$COMPILE_OUT" | grep -v "^$" || true

# CGC의 미정의 이름 경고는 gcc까지 넘기지 않고 FX 컴파일 오류로 승격한다.
if echo "$COMPILE_OUT" | grep -q "\[FL Warn\] 정의되지 않은 이름:"; then
  echo "❌ FX 심볼 검사 실패 — 정의되지 않은 함수/변수가 있습니다." >&2
  exit 1
fi
if echo "$COMPILE_OUT" | grep -q "\[CGC-ERR\]"; then
  echo "❌ FX 코드 생성 오류 — C/gcc 컴파일을 중단합니다." >&2
  exit 1
fi

# W1/W2/W3 경고 있으면 강조 출력
WARN_COUNT=$(echo "$COMPILE_OUT" | grep -c "\[W[123]\]" || true)
if [ "$WARN_COUNT" -gt 0 ]; then
  echo ""
  echo "⚠️  컴파일 경고 ${WARN_COUNT}개:"
  echo "$COMPILE_OUT" | grep "\[W[123]\]"
  echo ""
fi

# ─── 3. gcc: C → ELF ─────────────────────────────────────────────
if [ "$CHECK_ONLY" = 1 ]; then
  exit 0
fi
echo "⚙️  C → 바이너리 컴파일..."
FFI_FLAGS=()
if [ "${FX_ENABLE_FFI:-0}" = 1 ]; then
  if ! ffi_flags=$(pkg-config --cflags --libs libffi); then
    echo "❌ FX_ENABLE_FFI=1 requires the libffi development headers and pkg-config metadata." >&2
    exit 1
  fi
  read -r -a FFI_FLAGS <<< "$ffi_flags"
  FFI_FLAGS=(-DFL_ENABLE_FFI "${FFI_FLAGS[@]}")
fi
if [ "$NO_NET" = "1" ]; then
  echo "   + --no-net: HTTP/WS/crypto stub 사용 (openssl/curl 불필요)"
  NET_SRCS="$RUNTIME_DIR/http-stub.c $RUNTIME_DIR/websocket-stub.c $RUNTIME_DIR/http_client-stub.c $RUNTIME_DIR/crypto-stub.c $RUNTIME_DIR/sse.c"
  NET_LIBS=""
  EXTRA_CFLAGS="-DFL_NO_CRYPTO"
else
  NET_SRCS="$RUNTIME_DIR/http.c $RUNTIME_DIR/websocket.c $RUNTIME_DIR/http_client.c $RUNTIME_DIR/sse.c"
  NET_LIBS="-lssl -lcrypto -lcurl"
  EXTRA_CFLAGS=""
fi

RUNTIME_SRCS="$RUNTIME_DIR/core.c $RUNTIME_DIR/collection.c $RUNTIME_DIR/io.c \
  $RUNTIME_DIR/json.c $RUNTIME_DIR/math.c $RUNTIME_DIR/process.c \
  $RUNTIME_DIR/error.c $NET_SRCS $RUNTIME_DIR/aliases.c \
  $RUNTIME_DIR/sqlite.c $RUNTIME_DIR/debug.c $RUNTIME_DIR/gc.c \
  $RUNTIME_DIR/jit.c $RUNTIME_DIR/fx-builtin-shim.c \
  $RUNTIME_DIR/regex.c $RUNTIME_DIR/smtp.c $RUNTIME_DIR/pdf_ttf.c $RUNTIME_DIR/pdf_img.c"

if [ "${FX_ENABLE_FFI:-0}" = 1 ]; then
  RUNTIME_SRCS="$RUNTIME_SRCS $RUNTIME_DIR/ffi.c"
fi

# mariadb.c는 dlopen 방식이라 헤더 불필요 — 항상 포함
if [ -f "$RUNTIME_DIR/mariadb.c" ]; then
  RUNTIME_SRCS="$RUNTIME_SRCS $RUNTIME_DIR/mariadb.c"
  echo "   + MariaDB dlopen 바인딩 포함"
fi

# user-fns.c — fl-source-manager 관리 (있으면 자동 포함)
if [ -f "$RUNTIME_DIR/user-fns.c" ]; then
  RUNTIME_SRCS="$RUNTIME_SRCS $RUNTIME_DIR/user-fns.c"
fi

if ! gcc -O2 -Werror=implicit-function-declaration -o "$OUTPUT" "$C_FILE" $RUNTIME_SRCS \
  -I "$RUNTIME_DIR" $EXTRA_CFLAGS \
  -rdynamic -lpthread -lm -ldl -lsqlite3 $NET_LIBS "${FFI_FLAGS[@]}" \
  -w 2>"$GCC_LOG"; then
  echo "❌ gcc 컴파일 실패:"
  cat "$GCC_LOG"
  exit 1
fi

case "$OUTPUT" in
  /*) RUN_PATH="$OUTPUT" ;;
  *) RUN_PATH="./$OUTPUT" ;;
esac
echo ""
echo "✅ 빌드 완료: $RUN_PATH"
echo "   크기: $(du -sh "$OUTPUT" | cut -f1)"
echo "   실행: $RUN_PATH"
