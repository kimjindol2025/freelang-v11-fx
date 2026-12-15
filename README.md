# FX · FreeLang v11

FX는 S-expression 소스를 C로 컴파일하는 FreeLang v11 계열의 네이티브 언어입니다.
함수에 선택적 타입 힌트를 붙이고, 불변 컬렉션과 레코드를 모듈로 구성할 수 있습니다.
Linux 빌드에서 생성한 실행 파일은 Node.js 없이 실행됩니다.

[빠른 시작](#빠른-시작) · [현재 기능과 검증 범위](#현재-기능과-검증-범위) · [언어와 도구](#언어와-도구) · [앱 카탈로그](#fx-앱-카탈로그)

[프로젝트 홈페이지](https://kimjindol2025.github.io/freelang-v11-fx/) · [언어 입문](FX-FOR-CLAUDE.md) · [API 레퍼런스](CLAUDE.md)

## 빠른 시작

Linux에서 Bash, Python 3, GCC, SQLite·OpenSSL·libcurl 개발 파일이 필요합니다.
`fx` CLI는 Node.js로 실행합니다. 셀프호스트 CGC를 처음 빌드할 때는
사용 가능한 시드 CGC가 필요합니다. 자동으로 찾지 못하면 시드의 절대 경로를
`CGC_BIN`에 지정합니다.

```bash
# 저장소 루트에서 현재 소스로 CGC 빌드
./fl-build.sh self/cgc-main.fl /tmp/fx-cgc
export CGC_BIN=/tmp/fx-cgc

# 타입 힌트 실행과 기본 회귀 검증
./fx run tests/type-hints/main.fl
./tests/run-tests.sh
./fl-build.sh clean all
```

아래 내용을 `hello.fx`에 저장합니다.

```clojure
(defn greet "이름에 인사말을 붙입니다." [name:String]:String
  (str "Hello, " name))

(deftest greet-check (= (greet "Ada") "Hello, Ada"))
(println (greet "Ada"))
```

```bash
./fx run hello.fx
./fx test hello.fx
./fx doc hello.fx
```

실행하면 `Hello, Ada`를 출력합니다. `fx test`는 `greet-check`를 실행하고,
`fx doc`은 함수 시그니처와 docstring을 Markdown으로 출력합니다.

## 현재 기능과 검증 범위

| 기능 | 현재 지원 및 검증 |
| --- | --- |
| [타입 힌트](#선택적-함수-타입-힌트) | `defn`의 인자·반환값 힌트. 확정된 불일치는 컴파일 진단, 동적 값은 런타임 검사 |
| [FFI](#네이티브-공유-라이브러리-호출) | 선택적 libffi 빌드. Linux x86-64 공유 라이브러리 호출 검증. Windows 로더 실행은 미검증 |
| [개발자 도구](#패키지-편집기-문서와-테스트) | `fx install`, `fx lsp`, `fx doc`, `fx test`. 직접 의존성과 공개·최상위 심볼, 파일 단위 테스트 지원 |
| [최적화](#셀프호스트-cgc-최적화-범위) | 안전한 리터럴 상수 폴딩, 작은 직접 호출 인라인, 즉시 소비되는 벡터 리터럴의 할당 제거 |
| [모듈과 레코드](#모듈과-레코드-네이티브-fx) | `import`/`export`, 파일 스코프, `defrecord`, 불변 갱신, Map 변환과 JSON 직렬화 |

2026-12-16 최종 작업본에서 기본 회귀 **10/10**과
`./fl-build.sh clean all`의 셀프호스트 고정점 **A=B=C**를 확인했습니다.
타입 힌트, Linux FFI 활성화·비활성화, 패키지·LSP·문서·테스트,
최적화의 생성 C와 실행 결과도 각각 검증했습니다.

```bash
# CGC_BIN에 현재 소스로 빌드한 컴파일러를 지정한 상태에서 실행
python3 tests/tools/run.py
bash tests/optimizer/run.sh
# libffi 개발 헤더와 pkg-config 메타데이터가 있는 Linux에서 실행
bash tests/ffi/run.sh
```

## Native Stage 0

> FreeLang v11은 검증된 Native C Stage 0에서 시작해 Node·npm·TypeScript·JavaScript·기존 `cgc-bin` 없이 자기 compiler를 재생성하며, Stage 1부터 canonical fixed point로 수렴한다.

FreeLang C native compiler는 자기 자신의 소스를 연속 3세대 생성하고 동일한
SHA-256 산출물로 수렴한다. 검증기와 배열형 loop 회귀 테스트는 다음 파일에
있다.

```text
scripts/verify-native-bootstrap.sh
bootstrap/stage0.c
tests/native-bootstrap/array-loop.fl
```

검증 명령:

```bash
./scripts/verify-native-bootstrap.sh
```

검증 결과:

```text
stage0 → stage1 → stage2 → stage3  PASS
stage2 == stage3                   PASS
array loop C 실행           PASS
clean checkout 재현         PASS
Node/npm/TS/JS/cgc-bin 호출   0
AFJ 파일 접근                 0
GitHub Actions 필수 gate      PASS
```

검증기는 저장소 기준 경로를 사용하고 `runtime/user-fns.c`를 포함한다.
Native Stage 0 기본 설치 경로는 `bootstrap/stage0-bin`이며, 상세 공식
선언은 [`docs/NATIVE-STAGE0.md`](docs/NATIVE-STAGE0.md)에 있다.

## FX 앱 카탈로그

| 앱 | 포트 | 설명 |
|----|------|------|
| `fx-sqlite-browser` | 40286 | SQLite DB 브라우저 (테이블·CRUD·SQL 콘솔) ✓검증 |
| `fx-server-monitor` | 40288 | HTTP 서비스 health (Outside-In·가용성%) ✓검증 |
| `fx-live-monitor` | 40290 | 실시간 서비스 health (websocket) |
| `fx-chat` | 40291 | 실시간 채팅 |
| `fx-demo` | 40295 | fx 언어 데모 |
| `fx-world` | 40296 | 환율/날씨 API |
| `fx-queue` | 40297 | 작업 큐 |
| `fx-mail` | 40299 | 메일 발송 (sendmail) |
| `fx-notify` | 40300 | 이벤트 버스 알림 |
| `fx-monitor` | 40301 | 시스템 모니터 (Inside-Out·CPU/Mem/PM2) |
| `fx-deploy` | 40302 | 배포 엔진 |
| `fx-cron` | 40303 | 인터벌 스케줄러 |
| `fx-kv` | 40304 | Key-Value 스토어 |
| `fx-log` | 40305 | 중앙 로그 수집 |
| `fx-auth` | 40306 | 인증 서버 |
| `fx-proxy` | 40307 | 리버스 프록시 + 로드밸런서 |
| `fx-search` | 40308 | TF 역인덱스 검색 엔진 |
| `fx-short` | 40309 | URL 단축기 (`apps/`) |
| `fx-dashboard` | 40310 | 읽기전용 운영 콘솔 (7패널) ✓검증 |
| `fx-files` | — | 파일 탐색기 (CLI/FS) |

> 모니터 3종 = `fx-monitor`(Inside-Out) + `fx-server-monitor`·`fx-live-monitor`(Outside-In). 상세 `docs/decisions/MONITOR-AXES.md`.

## 레거시 참조 구현

| 파일 | 내용 |
|------|------|
| `bootstrap.js` | 11.5.1 **patched 참조구현** — builtin first-class 일반화 + evalBuiltin 누락 case 복구. gateway demo **22/22 PASS** |
| `INTEGRATION-BASELINE.md` | 11.7.11 통합 조사 결론 — Source of Truth, 회귀 분석, 이식 목록, 결정 |
| `patches/711-regression-port.patch` | 최신 소스(11.7.11, base `b76ddf23`)에 적용할 회귀 수정 패치 |
| `patches/711-regression-port.base` | patch 기준 커밋 SHA |

### 11.7.11 통합 조사

- 원격 `freelang-v11` master(11.7.11)는 최신 소스 구조(src/ 537모듈)이나 **회귀 수정판이 아님** — 빌드된 11.7.11도 mod/swap!update/strlen/gateway 동일 회귀 보유.
- **현재 기준선 = 운영 11.5.1 + 이 리포의 fx 패치**(검증완료).
- 통합 명분 = 모듈화/빌드체계뿐(안정성 이득 없음) → 서두를 이유 없음.

레거시 `bootstrap.js` 실행에는 운영 `freelang-v11/stdlib`이 필요합니다.
패치 기준과 검증 기록은 [통합 조사 문서](INTEGRATION-BASELINE.md)에 있습니다.

## 언어와 도구

### 네이티브 표준 함수의 호출 계약

빠른 시작에서 빌드한 CGC를 지정한 상태에서 호출 계약을 검증할 수 있습니다.

```bash
./fx run tests/stdlib-errors.fl
```

`clean all`은 임시 디렉터리에서 CGC를 새로 빌드하고 셀프호스트 고정점을 검증합니다.

현재 소스로 빌드한 CGC에서는 고정 인자 표준 함수에 인자를 너무 적게
또는 많이 전달하면 FX 런타임에서 `ArityError`를 발생시킵니다.
문자열, 컬렉션, 수치 함수 등의 시그니처에 인자 타입이 맞지 않으면
`TypeError`를 발생시킵니다. 두 오류는 `try` / `catch`로 처리할 수
있으며, 오류 맵의 `:type`과 `:message`로 구분합니다. 가변 인자 특수
형식과 직접 호출하는 C 확장은 각자의 시그니처를 따릅니다.

- 고정 네이티브 함수와 등록된 C 이름은 같은 검사 경로를 사용합니다.
  예를 들어 `sqlite_open`, `sqlite_exec`, `sqlite_one_p`는 SQLite의
  FX 별칭입니다. DB 핸들과 SQL은 문자열이며, 파라미터는 벡터 또는
  `nil`입니다. 정상적으로 일치하는 행이 없으면 `sqlite_one`은 `nil`을 반환합니다.
  등록되지 않은 C 확장은 C 헤더의 시그니처와 빌드 환경을 따릅니다.
  스칼라·포인터·C 가변 인자가 있는 `fl_str_n` 같은 내부 함수는
  직접 FX 호출 계약에 포함되지 않습니다. 문자열 연결에는 `str`을 사용합니다.
- 명시적 `fn`과 `defn`은 선언한 인자 개수만 받습니다. `%`를 쓰지 않는
  `#(...)`는 인자 0개 또는 1개로 호출할 수 있습니다. `swap!`은 atom과
  함수가 필요하며, 현재 값에 추가 인자를 이어 붙여 그 함수를 호출합니다.
  `comp`는 함수 두 개, `run-parallel`은 함수 벡터와 선택적인 예약 인자를 받습니다.
  작업 스레드에서 발생한 예외의 호출자 전달은 지원하지 않습니다.
- `if`는 조건과 참 분기, 선택적인 거짓 분기를 받습니다.
  `while`·`when`·`unless`에는 조건과 하나 이상의 본문 식이 필요하며,
  `loop`·`for`에는 바인딩과 본문이 필요합니다. 잘못된 형식은 컴파일
  오류입니다. `(do)`는 유효하며 `nil`을 반환합니다.
- `(get {} :missing)`, 범위를 벗어난 유효한 정수 인덱스, `(first [])`는
  `nil`입니다. `(get nil :key)`나 `(get [1] "0")`는 `TypeError`입니다.
  `str-index-of`는 유효한 문자열에서 검색어가 없으면 `-1`을 반환합니다.
- `(str-join "," ["a" "b"])`는 `"a,b"`입니다. 빈 벡터는 `""`을 반환하며,
  구분자나 원소가 문자열 타입이 아니면 `TypeError`입니다. `join`은
  벡터와 구분자를 반대 순서로 받습니다.
- `(memory-stats)`는 인자 없이 런타임의 메모리 통계 맵을 반환합니다.
  벡터는 `[...]` 또는 `(list ...)`, 맵은 `{...}`로 생성합니다.
  `vector`, `array`, `hash-map`은 네이티브 내장 생성자 이름이 아닙니다.
  레거시 `zip-with`는 현재 두 벡터를 받는 `zip` 별칭입니다.

`recur`는 가장 가까운 `loop`, `for` 또는 `defn`의 꼬리 위치에서
그 반복 변수 또는 매개변수에 대응하는 인자를 받습니다. `for`에서는
현재 원소에 대한 본문을 새 반복 변수 값으로 다시 실행합니다. 람다
자체에 대한 `recur`는 컴파일 오류이며, 람다 안의 명시적 `loop`나
`for`는 독립적인 반복 경계를 만듭니다.
`try`·`case`·`match` 경계를 넘는 `recur`도 컴파일 오류입니다.
경계 안쪽에서 선언한 `loop`의 `recur`는 허용됩니다.

### 선택적 함수 타입 힌트

현재 소스로 빌드한 CGC를 지정하고 `fx run` 또는 `fl-build.sh`로 빌드하면
`defn`의 매개변수와 반환값에 타입을 붙일 수 있습니다.

```clojure
(defn greet [name:String]:String (str "Hello, " name))
(defn decorate [$name:String suffix] (str $name suffix))
(println (greet "Ada"))
```

매개변수 이름과 타입은 공백 없이 `name:String` 또는 `$name:String`으로
씁니다. 반환 힌트도 매개변수 벡터에 붙여 `]:String`으로 쓰며, 각각
생략할 수 있습니다. 기존 키워드 본문 `(defn label [] :ready)`는 그대로
동작합니다. 지원 타입은 `String`, `Int`(`Integer`), `Float`, `Number`,
`Bool`(`Boolean`), `Nil`, `Vector`(`Array`), `Map`, `Record`,
`Function`, `Any`입니다. `Number`는 정수와 실수를 모두 받습니다.

리터럴, 일부 연산, 지역 바인딩 및 알려진 함수의 계약에서 불일치가
확정되면 전처리기가 원본 파일의 줄과 열을 보고하고 C 생성을 중단합니다.
조건문의 반환 분기 중 잘못된 타입이 확정된 분기도 같은 방식으로 진단합니다.
조회 결과나 알 수 없는 함수 값처럼 정적으로 결정되지 않는 값은 함수 진입과
반환 시 검사하며, 불일치하면 `try` / `catch`로 처리할 수 있는 `TypeError`가
발생합니다. 직접 호출, 함수 값 호출, 모듈 호출과 `defn`의 `recur`에 같은
계약을 적용합니다.

힌트는 값의 타입을 강제 변환하거나 지역 변수를 선언하지 않습니다.
컨테이너 원소 타입, 사용자 정의 타입 이름, 익명 함수 시그니처 및 전체
프로그램의 흐름 추론은 지원 범위 밖입니다. 원본의 힌트 문법과 모듈 선언은
FX 빌드 전처리기가 해석하므로, CGC를 직접 실행할 때는 전처리된 FX가 필요합니다.

### 네이티브 공유 라이브러리 호출

현재 소스로 빌드한 CGC와 libffi 개발 헤더 및 `pkg-config` 메타데이터가
있는 환경에서 `FX_ENABLE_FFI=1 ./fx run app.fx` 또는
`FX_ENABLE_FFI=1 ./fl-build.sh app.fx`로 활성화합니다. 별도 SDK는
`PKG_CONFIG_PATH`와 필요 시 `PKG_CONFIG_SYSROOT_DIR`로 지정할 수 있습니다.
기본 빌드는 libffi에 링크하지 않으며, 기본 빌드에서 `ffi-call`을 호출하면
`FFIUnavailable`이 발생합니다.

```clojure
(ffi-call "./libexample.so" "subtract" "int" ["int" "int"] [19 7])
```

인자는 순서대로 라이브러리 경로, 함수 심볼, C 반환 타입, C 매개변수 타입 벡터,
FX 인자 벡터입니다. libffi의 플랫폼 기본 C ABI로 최대 32개의 고정 인자를
전달합니다. 타입은 문자열로 전달합니다.

| C 타입 | FX 인자 및 반환값 |
| --- | --- |
| `"int"` | C `int` 범위의 FX 정수 |
| `"float"` | FX 숫자를 C `float`으로 전달하고, 반환값은 FX 실수 |
| `"double"` | FX 숫자를 C `double`로 전달하고, 반환값은 FX 실수 |
| `"char*"` | NUL 없는 FX 문자열 또는 널 포인터를 나타내는 `nil` |
| `"void*"` | `ffi-call`이 반환한 불투명 포인터 또는 `nil` |
| `"void"` | 반환 선언 전용. FX에서 `nil` 반환 |

같은 경로로 연 라이브러리의 핸들은 프로세스 종료까지 재사용합니다.
`char*` 인자는 호출 동안만 유효한 쓰기 가능한 복사본입니다. C 함수는 이
버퍼를 보관하거나 해제할 수 없으며, 쓰기 범위는 종결 NUL을 포함한 원래
문자열 길이로 제한됩니다. `char*` 반환값은 호출 직후 FX 문자열로 복사합니다.
반환 버퍼의 소유권과 해제는 C API 계약을 따릅니다. `void*`는 주소만
보존하며 FX가 대상 메모리를 해제하거나 수명을 연장하지 않습니다.
해제가 필요한 포인터는 해당 라이브러리의 해제 함수를 명시적으로 호출합니다.
임시 문자열 버퍼 안의 주소가 `void*`로 반환되면 `FFIPointerError`가 발생합니다.

라이브러리 로드 실패는 `FFILoadError`, 심볼 조회 실패는 `FFISymbolError`,
지원하지 않는 타입 선언은 `FFISignatureError`입니다. 인자 개수와 값 오류는
`ArityError`와 `TypeError`로 보고합니다. 함수의 실제 C 선언과 전달한
서명은 호출자가 일치시켜야 합니다. 로더는 함수의 실제 타입을 검사할 수
없으며 잘못된 서명이나 포인터는 프로세스를 종료시킬 수 있습니다.
신뢰할 수 있는 라이브러리의 함수 심볼만 지정하세요. 가변 인자, 콜백,
구조체 값 및 호출 규약 지정은 지원하지 않습니다.

Linux x86-64에서는 `dlopen`/`dlsym` 경로를
`CGC_BIN=/path/to/current/cgc bash tests/ffi/run.sh`로 검증합니다.
Windows 로더 코드는 UTF-8 경로를 `LoadLibraryW`에 전달하고
`GetProcAddress`로 심볼을 찾습니다. Windows에서는 전체 FX 빌드와 DLL
호출을 아직 검증하지 않았습니다.

### 패키지, 편집기, 문서와 테스트

`fx install`은 현재 디렉터리의 `.projectrc.json`에서 직접 의존성을 읽습니다.
로컬 의존성은 경로로, Git 의존성은 로컬 저장소 경로나 HTTPS URL과
40자리 커밋 SHA로 선언합니다. `entry`의 기본값은 `main.fl`입니다.

```json
{
  "dependencies": {
    "local-math": {"path": "../math"},
    "strings": {
      "git": "../strings-repo",
      "rev": "0123456789abcdef0123456789abcdef01234567",
      "entry": "src/main.fl"
    }
  }
}
```

```clojure
(import "pkg:local-math" :as math)
(require "pkg:strings" :as strings)
```

설치 시 패키지의 소스 스냅샷을 `.fx/packages/`에 저장하고 내용의 SHA-256과
Git 리비전을 `fx.lock.json`에 기록합니다. 설치는 저장소와 파일을 읽어
복사하며 패키지 스크립트를 실행하지 않습니다. 캐시의 내용 해시는 설치
시점에 확인합니다. 가져오기에서는 잠금 항목에 해당하는 캐시의 진입 파일을
사용합니다. 로컬 파일 변경은 설치를 다시 실행할 때 새 스냅샷으로 반영되며,
같은 Git 리비전의 검증된 캐시를 재사용합니다. 설치 실패 시 이전 잠금
파일과 그 잠금이 참조하는 파일이 유지됩니다. 버전 범위와 전이 의존성의
자동 설치는 지원하지 않습니다.

`fx lsp`를 편집기의 stdio 언어 서버로 설정합니다. UTF-16 위치를 사용하며,
열린 로컬 FX 파일의 전체 문서 변경을 받아 구문·함수 호출·모듈·타입 힌트
진단을 게시합니다. 자동완성은 내장 이름, 현재 파일의 최상위 선언,
가져온 모듈의 공개 이름을 대상으로 합니다. 정의 이동은 현재 파일의
최상위 선언과 별칭이 붙은 모듈 심볼을 지원합니다.

```clojure
(ns example)
(export increment)
(defn increment "정수에 1을 더합니다." [value:Int]:Int (+ value 1))
(deftest increment-check (= (increment 4) 5))
```

- `fx doc example.fl -o API.md`는 공개 함수의 시그니처와 이름 바로 뒤의
  docstring을 Markdown으로 추출합니다. `-o`를 생략하면 표준 출력에
  씁니다. 모듈에서는 `export`된 함수만 포함합니다.
- `fx test example.fl`은 지정한 파일의 최상위 `deftest`를 선언 순서로
  실행합니다. 본문의 마지막 값이 참이면 통과합니다. 거짓, `nil`,
  잡을 수 있는 예외는 실패 이름을 출력하며 다음 테스트를 계속 실행합니다.
  전체 통과는 종료 코드 0, 실패나 빈 테스트 파일은 비정상 종료입니다.
  일반 빌드에서는 테스트 본문을 실행하지 않습니다.

최신 CGC를 지정한 `CGC_BIN=/path/to/current/cgc python3 tests/tools/run.py`로
임시 프로젝트에서 도구 네 가지의 성공 및 오류 경로를 검증할 수 있습니다.

### 셀프호스트 CGC 최적화 범위

- **상수 폴딩**은 정규 십진 정수 리터럴의 이항 `+`, `-`, `*`와
  스칼라 리터럴의 `not`에 적용합니다. 정수 피연산자와 중간 결과를
  ±999,999,999로 제한해 컴파일러의 계산에서 오버플로가 발생하지 않게
  합니다. 범위를 벗어나는 계산, 선행 0이 있는 리터럴, 실수 연산, 나눗셈과
  타입 오류가 가능한 식은 기존 런타임 경로를 사용합니다.
- **직접 호출 인라인**은 매개변수 0개 또는 1개와 순수한 단일식 본문을 가진
  최상위 `defn`에 적용합니다. 스칼라 반환, 매개변수, `not`, `nil?`,
  짧은 조건식, 안전성이 입증된 작은 정수 연산이 대상입니다. 호출 인자는
  원래 호출과 같이 한 번 평가하며, 기존 호출 프레임의 위치 기록을
  보존합니다. 타입 힌트가 있는 함수와 재귀 함수, 함수 값 호출, 이름이
  변수나 함수 값으로도 사용되는 경우는 원래 호출을 유지합니다.
- **벡터 할당 제거**는 작은 정수·불리언·`nil` 리터럴로만 구성된 벡터의
  즉시 `length`와 정수 리터럴 인덱스의 `get`에 적용합니다. 범위를
  벗어난 인덱스는 그대로 `nil`입니다. 원소 평가에 부작용이 있거나
  인덱스가 동적이거나 벡터가 다른 코드에 전달되면 기존 할당 경로를
  사용합니다.

`CGC_BIN=/path/to/current/cgc bash tests/optimizer/run.sh`는 생성 C와
실행 결과를 함께 검사합니다. 현행 JIT는 x86-64 프로브와 직접 테스트
함수의 제한된 정수 패턴을 다룹니다. 일반 함수 호출은 C 엔트리를
호출합니다. 향후 핫루프 JIT를 평가할 때는 같은 워크로드에서 워밍업 비용,
실행 시간, 할당량·RSS, 코드 캐시 크기와 C 폴백 빈도를 함께 비교해야
합니다.

### 모듈과 레코드 (네이티브 FX)

`fx build`, `fx run`, `fx check` 및 `fl-build.sh`는 모듈과 구조체를
일반 FX 코드로 변환한 후 CGC에 전달합니다.

```clojure
;; model.fl
(ns model)
(defrecord User [name age])
(export User)

;; main.fl
(require "model.fl" :as model)
(let [$original (model/User "Ada" 30)
      $updated (assoc $original :age 31)]
  (println (get $original :age)) ; 30
  (println (get $updated :age))) ; 31
```

- `require`와 `import`는 상대 경로를 해당 선언이 있는 파일에서 해석합니다.
  별칭을 생략하면 `ns` 이름 또는 파일 이름을 사용합니다. 호출은
  `(alias/function ...)`, 전역 값은 `$alias/value` 형식입니다.
  `export`로 공개한 이름만 가져올 수 있으며, 같은 파일은 한 번 초기화됩니다.
  기존 `load`는 레거시 파일의 공용 스코프 인라인을 계속 지원합니다.
- `(defrecord User [name age])`와 기존 `defstruct`는 같은 불변 레코드를 생성합니다.
  필드는 기본적으로 모든 값을 받으며, 기존 `[age int]` 형태로 런타임
  타입 검사를 지정할 수 있습니다. 지원 타입은 `any`, `int`, `float`, `number`,
  `bool`, `nil`, `string`, `vector`, `map`, `function`, `record`입니다.
  생성자의 인자 순서는 필드 선언 순서입니다. 생성자를 직접 호출할 때는
  컴파일 전에 인자 개수를 확인합니다.
- `get`과 `assoc`는 문자열 및 키워드 필드 이름을 받습니다.
  `record-get`과 `record-set`은 구조체 전용입니다.
  미정의 필드는 `FieldError`, 필드나 대상의 타입 불일치는 `TypeError`를 발생시킵니다.
  갱신은 새 구조체를 반환합니다.
- `(record->map value)`는 선언 순서대로 필드를 담은 일반 Map을 반환합니다.
  `json-stringify`는 같은 필드를 JSON 객체로 직렬화하며, 역직렬화한 결과는
  일반 Map입니다. `=`는 선언과 필드 값이 같은 레코드를 동등하게 취급합니다.
  다른 파일에서 선언된 동명 레코드는 구분합니다. 필드 안의 벡터와 Map은
  원소와 삽입 순서를 재귀적으로 비교하며, 일반 벡터와 Map의 `=` 규칙은 그대로입니다.
  타입 ID는 현재 컴파일 단위에서 선언 파일의 순서와 이름으로 정합니다.
  같은 파일을 레거시 `load`와 `import` 양쪽에서 사용해도 선언의 ID는 같습니다.
