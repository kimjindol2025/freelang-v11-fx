# freelang-v11-fx

FreeLang v11 조상 계열에서 분기한 **FX C 네이티브 언어 계열** + 앱 생태계.
AFJ Language와 같은 언어가 아니며, 공통 S-expression 뿌리만 공유한다.
(원칙: 기록이 증명이다)
- **언어/빌드 입문**: `FX-FOR-CLAUDE.md` · **API 레퍼런스**: `CLAUDE.md` · **함정 명세**: `FX-TRAPS.airc`
- **빌드**: `bash fl-build.sh <app>/server.fl <out>` (이 노드 aarch64: `.fl-build-root.sh`)
- **문서**: `docs/{status,decisions,reports,architecture}/`

🌐 **프로젝트 홈페이지**: [FreeLang v11 소개 및 Native Stage 0](https://kimjindol2025.github.io/freelang-v11-fx/)

## ✅ Native Stage 0 및 C 셀프호스팅 고정점 — 공식 검증 완료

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

## 🗂 fx 앱 카탈로그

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

## 구성

| 파일 | 내용 |
|------|------|
| `bootstrap.js` | 11.5.1 **patched 참조구현** — builtin first-class 일반화 + evalBuiltin 누락 case 복구. gateway demo **22/22 PASS** |
| `INTEGRATION-BASELINE.md` | 11.7.11 통합 조사 결론 — Source of Truth, 회귀 분석, 이식 목록, 결정 |
| `patches/711-regression-port.patch` | 최신 소스(11.7.11, base `b76ddf23`)에 적용할 회귀 수정 패치 |
| `patches/711-regression-port.base` | patch 기준 커밋 SHA |

## 핵심 결론 (INTEGRATION-BASELINE.md 요약)

- 원격 `freelang-v11` master(11.7.11)는 최신 소스 구조(src/ 537모듈)이나 **회귀 수정판이 아님** — 빌드된 11.7.11도 mod/swap!update/strlen/gateway 동일 회귀 보유.
- **현재 기준선 = 운영 11.5.1 + 이 리포의 fx 패치**(검증완료).
- 통합 명분 = 모듈화/빌드체계뿐(안정성 이득 없음) → 서두를 이유 없음.

## 711 회귀패치 재적용

```bash
git clone https://gogs.dclub.kr/kim/freelang-v11.git /tmp/v11
cd /tmp/v11 && git checkout $(cat <fx>/patches/711-regression-port.base)
git apply <fx>/patches/711-regression-port.patch
npm install esbuild --no-save && node scripts/build.js   # bootstrap.js 재생성
# 검증: node bootstrap.js run <gateway>/demo.fl → 22/22 PASS
```

## stdlib / 실행

`stdlib/` 는 이 리포에 미포함(운영 `freelang-v11/stdlib` 에서 링크·복사).
실행: `node bootstrap.js run <file.fl>` (stdlib 필요).

### 네이티브 표준 함수의 호출 계약

현재 셀프호스트 CGC를 빌드하고 지정하면 아래 호출 계약을 검증할 수 있습니다.

```bash
./fl-build.sh self/cgc-main.fl /tmp/fx-cgc
CGC_BIN=/tmp/fx-cgc ./fx run tests/stdlib-errors.fl
./fl-build.sh clean all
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
