# 추가 기능 안내서 (한국어, 입문자용)

이 문서는 브랜치 `canfd-p4`(통합 브랜치)에 새로 들어간 기능을 설명한다.
대상은 두 사람이다.

- 며칠 지나면 세부 내용을 잊는 하드웨어 엔지니어(이 스코프의 주인)
- 오실로스코프도, AI 에이전트도 처음인 사람

문장은 짧게 썼다. 용어는 처음 나올 때 풀어 썼고, 맨 끝 8장 용어집에도 모았다.
`[미검증]` 표시는 "실제 스코프에서 아직 확인하지 않았다"는 뜻이다. 그런 내용은 믿기 전에 직접 확인한다.

기준 사실(2026-12 벤치에서 확인):

- 통합 빌드 `a7543cd1`(GCC 10, 871,424 바이트)이 실제 스코프에서 부팅했다.
- 프로토콜 버전 1.36, 기능 플래그(caps) `UI_CONTROL`, `UI_DISPLAY`, `CANFD_EYE`, `REBOOT`가 보고됐다.

---

## 1. 이 프로젝트가 뭔가

**FNIRSI 1013D**는 태블릿 모양의 싼 2채널 오실로스코프다.
**오실로스코프(스코프)**는 전압이 시간에 따라 어떻게 변하는지 화면에 그려 주는 측정기다.

이 저장소는 세 가지를 만든다.

1. **오픈 펌웨어**: 스코프 안에서 도는 프로그램. 원래 펌웨어 대신 SD 카드에서 부팅한다.
   원래 펌웨어는 스코프 내부 플래시에 그대로 남아 있다.
2. **MCP 서버**(`fnirsi1013d-mcp`): PC에서 도는 파이썬 프로그램.
   USB로 스코프와 대화하고, 그 기능을 AI 에이전트가 쓸 수 있는 "도구(tool)" 묶음으로 내놓는다.
   **MCP**(Model Context Protocol)는 AI가 외부 프로그램의 도구를 부르는 표준 방식이다.
3. **PC용 명령줄 도구**: `fnirsi1013d-sd`(SD 카드 읽기·쓰기), `fnirsi1013d-flash`(펌웨어 올리기) 등.

전체 연결은 이렇다.

```
  사람 ──(한국어로 부탁)──> AI 에이전트 (Claude Code 등)
                               │  도구 호출 (예: scope_view {"mode": "spectrum"})
                               v
                        MCP 서버 fnirsi1013d-mcp  (PC, 파이썬)
                               │  USB 시리얼 (프로토콜 1.36)
                               v
   터치 화면 <───────> FNIRSI 1013D 스코프 (오픈 펌웨어, SD 카드에서 부팅)
   (사람도 동시에 조작)        │
                               v
                          측정 대상 회로 (프로브 CH1, CH2)
```

중요한 점: 사람과 AI는 **같은 설정**을 바꾼다. 원격 잠금이 없다.
사람이 화면을 터치해 바꾸면 AI가 다음에 읽을 때 바뀐 값을 본다. 나중에 바꾼 쪽이 이긴다.

MCP 서버 설치·연결은 [agent-setup.md](agent-setup.md)와 README의 "Let your AI agent use the scope"를 본다.
요약하면 이렇다.

```
fnirsi1013d-mcp --list-tools
claude mcp add --scope user fnirsi1013d -- fnirsi1013d-mcp --port auto
```

`--list-tools`는 스코프에 연결하지 않고 도구 목록만 보여 준다. 이 브랜치에서는 53개 도구가 나온다(최대 tier 3 기준).

---

## 2. 새로 추가된 기능 한눈에

**tier(안전 등급)**는 도구가 얼마나 "위험한" 일을 하는지 나타낸다([mcp-tools.md](mcp-tools.md) 2장).

- tier 0: 읽기만 한다.
- tier 1: 스코프 설정·화면을 바꾼다. 스코프 밖에는 영향이 없다.
- tier 3: 밖으로 영향이 있거나 되돌리기 번거로운 일. **확인 토큰**이 있어야 실행된다.

아래 표의 tier 1 도구는 인자 없이 부르면 tier 0처럼 읽기만 한다.

**caps 비트**는 펌웨어가 "나는 이 기능이 있다"고 알리는 플래그다. 도구는 이 비트를 보고, 없으면 바로 거절한다.

| 기능 | MCP 도구 | tier | 프로토콜 / caps 비트 | 처음 들어온 브랜치 |
|---|---|---|---|---|
| 화면 모드 전환: Scope / Spectrum / Waterfall / Density | `scope_view` | 1 | 1.33, bit 28 `UI_CONTROL` | `ui-control-p1` (P1) |
| 디지털 포스퍼(잔상 표시), 지속 시간, 팔레트 | `scope_view` | 1 | 1.33, bit 28 | P1 |
| Roll 모드와 roll 시간축 | `scope_view` | 1 | 1.33, bit 28 | P1 |
| X-Y 표시 | `scope_view` | 1 | 1.33, bit 28 | P1 |
| 스펙트럼 설정(채널, 창 함수, FFT 길이, 평균, 스케일, span, 중심) | `scope_spectrum_settings` | 1 | 1.33, bit 28 | P1 |
| 그리드, 선 모양, 밝기, UI Average, Always 50 %, 50 % 트리거, 위치 프리셋 | `scope_display` | 1 | 1.34, bit 29 `UI_DISPLAY` | `ui-control-p2` (P2) |
| 커서(시간·전압), 커서 잠금, 레코드 위치 | `scope_cursors` | 1 | 1.34, bit 29 | P2 |
| REF(기준 파형) 복사·표시·지우기, MATH | `scope_ref_math` | 1 | 1.34, bit 29 | P2 |
| Spectrum / Frequency response 측정 카드, Scope 카드의 소스 | `scope_cards` | 1 | 1.34, bit 29 | P2 |
| CAN FD 아이 다이어그램: 설정 | `scope_canfd_eye_config` | 1 | bit 30 `CANFD_EYE` (버전은 1.36 그대로) | `canfd-p4` (P4) |
| CAN FD 아이: 시작·일시정지·리셋·종료 | `scope_canfd_eye_control` | 1 | bit 30 | P4 |
| CAN FD 아이: 숫자 결과 | `scope_canfd_eye_result` | 0 | bit 30 | P4 |
| CAN FD 아이: PNG 그림 | `scope_canfd_eye_image` | 0 | bit 30 | P4 |
| CAN FD 아이: 신호 품질(배지·상세 창, `quality` 결과, 기준 설정) | `scope_canfd_eye_result` / `scope_canfd_eye_config` | 0 / 1 | 1.38, bit 30 | `canfd-render` |
| CAN FD 아이: ACK 에지 필터·유효성 게이트(`excluded`, `quality.gate`, `ack_filter`) | `scope_canfd_eye_result` / `scope_canfd_eye_config` | 0 / 1 | 1.39, bit 30 | `canfd-render` |
| CAN FD 아이: 설치 점검(신호 없음 N/A, 선 레벨·공통모드, 이벤트 로그, 힌트, `quality.lines` / `events` / `install_hints`, 오버레이 2쪽) | `scope_canfd_eye_result` / `scope_canfd_eye_config` | 0 / 1 | 1.42, bit 30 | `canfd-render` |
| CAN FD 아이: 최악 캡처의 원본 기록 | `scope_canfd_eye_worst_capture` | 0 | 1.42, bit 30 | `canfd-render` |
| CAN FD 아이: 마스크 모드 ISO Fixed(기본)/Auto-Track(참고), 참고 여유값, 세로 전압 눈금(`mask_mode`, `quality.reference_values`) | `scope_canfd_eye_result` / `scope_canfd_eye_config` | 0 / 1 | 1.40, bit 30 | `canfd-render` |
| CAN FD 아이: 열성(recessive) 비트 폭 tBit(Bus), ISO 11898-2:2016 참고 지표(등급에 쓰지 않음) (`quality.recessive_width`) | `scope_canfd_eye_result` | 0 | 1.41, bit 30 | `canfd-render` |
| CAN FD 아이: 스코프 위의 Study 페이지(CAN / CAN FD 물리계층 안내 9쪽, 영어 화면 + 이 문서의 한글판) | (터치 전용, MCP 없음) | - | 변경 없음 (1.41) | `canfd-render` |
| 스코프 재시작(재부팅) | `scope_reboot` | 3 | 1.36, bit 31 `REBOOT` | `reboot-cmd` |
| 화면을 스코프 SD 카드에 그림으로 저장 | `scope_save_picture` | 1 | 1.37 (cap 비트 없음) | `canfd-render` |

참고: 버전 1.35는 쓰지 않는다. CAN FD 아이는 자기 버전 번호가 없고 caps bit 30으로만 구분한다.

PC 도구 쪽 추가: `fnirsi1013d-sd write ... --reboot`, `fnirsi1013d-flash --persist-only --reboot`(4장).

---

## 3. 각 기능 사용법

형식은 모두 같다.

- **AI에게 이렇게 말한다**: 한국어 부탁 예시
- **AI가 부르는 도구**: 도구 이름과 JSON 인자. 직접 MCP 클라이언트로 불러도 된다.
- **보게 될 것**: 스코프 화면과 도구 응답에 나타나는 것

모든 도구는 응답에 `caveats`(주의 사항 목록)를 넣는다. 화면을 바꾸면
"the scope's screen was changed: tell the person what and why"가 들어간다. AI는 무엇을 왜 바꿨는지 알려 줘야 한다.

현재 상태만 보고 싶으면 인자 없이 부른다. 예: `scope_view {}`

### 3.1 화면 모드: 스펙트럼, 워터폴, 밀도 (`scope_view`)

- **스펙트럼(Spectrum)**: 신호를 주파수별 세기로 보여 준다. FFT(고속 푸리에 변환)로 계산한다.
- **워터폴(Waterfall)**: 스펙트럼을 시간 순서로 쌓아 색으로 보여 준다. 주파수가 시간에 따라 변하는 걸 본다.
- **밀도(Density)**: 스펙트럼의 각 점이 얼마나 자주 나왔는지 색으로 보여 준다.

AI에게:

> 스펙트럼 화면으로 바꿔줘.

```json
scope_view {"mode": "spectrum"}
```

> 워터폴로 보여줘. / 밀도 화면으로. / 다시 보통 파형 화면으로.

```json
scope_view {"mode": "waterfall"}
scope_view {"mode": "density"}
scope_view {"mode": "scope"}
```

보게 될 것:

- 스코프 화면이 해당 모드로 바뀐다.
- 응답의 `view.display_mode`가 바뀐 모드를 보여 준다.
- roll이 켜져 있었다면 꺼지고 `effects`에 `ROLL_FORCED_OFF`가 붙는다. 스펙트럼과 roll은 함께 켤 수 없다.
- Frequency response(보드 선도) 화면이 열려 있었다면 닫히고 `BODE_CLOSED`가 붙는다.

### 3.2 스펙트럼 세부 설정 (`scope_spectrum_settings`)

- **창 함수(window)**: FFT 전에 신호 양 끝을 부드럽게 줄이는 방법. `rect`, `hann`, `flattop`.
  진폭을 정확히 읽으려면 `flattop`, 일반적으로는 `hann`.
- **FFT 길이**: 1024, 2048, 4096. 길수록 주파수 해상도가 좋다.
- **span**: 화면에 보이는 주파수 폭. **centre**: 그 가운데 주파수.

AI에게:

> CH1 스펙트럼을 flat-top 창, 4096점, 16회 평균으로 해줘.

```json
scope_spectrum_settings {"analyse": "ch1", "window": "flattop", "fft_length": 4096, "average": 16}
```

> 스펙트럼을 보여주고 0~100 kHz 근처만 확대해줘.

```json
scope_spectrum_settings {"mode": "spectrum", "span": "100kHz", "centre": "50kHz"}
```

> 스펙트럼 설정 초기화해줘.

```json
scope_spectrum_settings {"reset": true}
```

인자 값 메모(도구 정의 그대로):

- `average`: `"off"`, `4`, `16`, `64`, `"max_hold"`
- `scale_db_per_div`: `5`, `10`, `20`
- `ref_level_db`: -100 ~ 60 (dBV)
- `span`: Hz 숫자(`10e3`) 또는 문자열(`"10kHz"`), 또는 `"full"`. 1-2-5 단계로 맞춰진다.
- `history_channel`: 워터폴·밀도가 보여 줄 채널 `"ch1"` / `"ch2"`

보게 될 것:

- `spectrum` 안에 실제 적용된 값이 다시 읽혀 나온다(`fft_length_used`, `span_hz`, `centre_hz` 등).
- span을 1-2-5 단계에 맞추면 caveat에 "snapped to the ladder"가 붙는다.
- span 변경이 샘플링 속도를 바꾸면 `effects`에 `TIMEBASE_CHANGED`가 붙는다.
- 스펙트럼이 화면에 없는데 span/centre만 주면 거절된다. `mode`를 같이 준다.

### 3.3 디지털 포스퍼 (`scope_view`)

**디지털 포스퍼(phosphor)**: 옛 아날로그 스코프의 형광 잔상처럼, 자주 지나간 픽셀은 밝게, 드물게 지나간 픽셀은 어둡게 그린다.
가끔 튀는 글리치를 찾을 때 쓴다.

AI에게:

> 포스퍼 켜고 잔상 1초, heat 색으로 해줘.

```json
scope_view {"phosphor": true, "persistence": "1s", "palette": "heat"}
```

> 포스퍼 화면 지워줘. / 포스퍼 꺼줘.

```json
scope_view {"clear_phosphor": true}
scope_view {"phosphor": false}
```

값: `persistence`는 `"0.2s"`, `"1s"`, `"5s"`, `"infinite"`. `palette`는 `"mono"`, `"heat"`.

보게 될 것:

- Scope 화면의 파형이 색 단계로 그려진다.
- 포스퍼는 Scope 화면이고 roll이 꺼져 있을 때만 그려진다. 아니면 스위치만 켜진 채로 남고
  `PHOSPHOR_SUSPENDED` 관련 caveat가 붙는다.

### 3.4 Roll 모드 (`scope_view`)

**Roll 모드**: 차트 기록계처럼 파형이 화면을 계속 흘러간다. 아주 느린 신호(초 단위)를 볼 때 쓴다.

AI에게:

> 1초/칸 roll 모드로 해줘.

```json
scope_view {"roll_time_per_div": "1s"}
```

> roll 꺼줘.

```json
scope_view {"roll": false}
```

값: `roll_time_per_div`는 `"50s"`, `"20s"`, `"10s"`, `"5s"`, `"2s"`, `"1s"`, `"500ms"`, `"200ms"`, `"100ms"`.
이 값을 주면 roll이 자동으로 켜진다. `roll: false`와 같이 주면 오류다.

보게 될 것:

- 화면이 오른쪽에서 왼쪽으로 흘러간다.
- roll을 끄면 200 us/div로 돌아간다.
- roll 중에는 caveat가 붙는다: 호스트 캡처(`scope_capture`)나 `scope_log`는 흐르는 화면을 멈추고,
  `scope_auto_set`, `scope_spectrum`은 쓸 수 없다.

### 3.5 X-Y 표시 (`scope_view`)

**X-Y**: 가로축을 시간 대신 CH1 전압, 세로축을 CH2 전압으로 그린다. 위상 비교(리사주 도형)에 쓴다.
**CH2가 켜져 있어야** 의미가 있다.

AI에게:

> CH2 켜고 X-Y 모드로 보여줘.

```json
scope_set_channel {"channel": "CH2", "enabled": true}
scope_view {"xy": true}
```

> X-Y 꺼줘.

```json
scope_view {"xy": false}
```

보게 될 것:

- 화면이 CH1 대 CH2 그림으로 바뀐다.
- caveat: "X-Y display: the screen plots CH1 against CH2; captures and measurements are unchanged".
  즉 화면만 바뀌고, 캡처 데이터와 측정값은 그대로다.

### 3.6 화면 모양과 트리거 도우미 (`scope_display`)

AI에게, 그리고 도구 호출:

| 부탁 | 도구 호출 |
|---|---|
| 그리드 꺼줘 | `scope_display {"grid": false}` |
| 파형을 점으로 그려줘 | `scope_display {"trace_style": "dots"}` (`"linear"`, `"dots"`, `"bars"`) |
| 화면 밝기 60 %로 | `scope_display {"screen_brightness": 60}` |
| 그리드 밝기 30 %로 | `scope_display {"grid_brightness": 30}` |
| 화면 평균(Average) 켜줘 | `scope_display {"ui_average": true}` |
| 트리거 레벨을 항상 신호 가운데로 | `scope_display {"always_50": true}` |
| 트리거 레벨을 지금 한 번만 50 %로 | `scope_display {"trigger_50": true}` |
| 트리거를 화면 왼쪽 25 % 위치로 | `scope_display {"trigger_position": "25%"}` (`"25%"`, `"50%"`, `"75%"`) |

용어:

- **UI Average**: 화면에 여러 번 찍은 파형의 평균을 보여 준다. 화면 전용이다. 호스트 캡처는 평균되지 않는다.
  roll 중, Sample Peak 중, 트리거 Single 모드에서는 적용되지 않는다.
- **Always 50 %**: 스코프가 트리거 레벨을 계속 신호의 중간값에 맞춘다.
- **50 % 트리거(`trigger_50`)**: 한 번만 맞춘다. RUN 상태, Scope 화면, 트리거 소스 CH1/CH2일 때만 된다.

보게 될 것:

- `display` 안에 다시 읽은 값. 트리거를 건드렸으면 `trigger` 요약도 나온다.
- `effects`: `LEVEL_CHANGED`(레벨 이동), `PRETRIGGER_CHANGED`, `AVERAGE_NOT_APPLIED`(켰지만 지금은 적용 안 됨).
- `screen_brightness: 0`은 허용되지만 화면이 거의 꺼진다. caveat가 붙는다.

### 3.7 커서와 레코드 위치 (`scope_cursors`)

**커서**: 화면에 긋는 기준선. 시간 커서 2개(세로선), 전압 커서 2개(가로선).
스코프가 두 선 사이의 시간 차이(T), 그 역수인 주파수(F), 전압 차이(Y)를 화면에 보여 준다.

위치는 **화면 픽셀**로 준다.

- 시간 커서 `t1`, `t2`: 열(column) 3 ~ 726. 3번 열부터 한 칸(division)이 50 픽셀. `t1 < t2`.
- 전압 커서 `v1`, `v2`: 행(row) 49 ~ 449. 49번 행이 맨 위. 한 칸이 50 픽셀. `v1 < v2`.

AI에게:

> 시간 커서를 켜서 2번째 칸부터 4번째 칸 사이를 재줘.

```json
scope_cursors {"time_cursors": true, "t1": 103, "t2": 203}
```

(3 + 2 x 50 = 103, 3 + 4 x 50 = 203)

> 전압 커서도 켜고, 위에서 2칸, 4칸 위치에 둬.

```json
scope_cursors {"volt_cursors": true, "v1": 149, "v2": 249}
```

> 커서 한 쌍을 같이 움직이게 해줘.

```json
scope_cursors {"move_together": true}
```

> 레코드의 다른 부분을 보여줘(트리거 지점을 화면 400번 열로).

```json
scope_cursors {"record_position": 400}
```

보게 될 것:

- 화면에 커서 선과 T / F / Y 값이 나온다(벤치에서 확인).
- 한 쌍 중 하나만 주면 다른 하나는 제자리에 있다.
- `record_position`이 레코드 밖이면 잘리고 `effects`에 `HPOS_CLAMPED`가 붙는다. roll·X-Y에서는 안 된다.
- Spectrum이나 Frequency response 화면이면 커서가 지금 보이지 않는다는 caveat가 붙는다.

### 3.8 REF와 MATH (`scope_ref_math`)

- **REF(기준 파형)**: 지금 화면의 파형을 메모리에 찍어 두고 겹쳐 보는 기능. 슬롯 8개.
  REF1~4는 CH1을, REF5~8은 CH2를 복사한다. SD 카드에 저장되지는 않는다.
- **MATH**: 두 파형의 합·차·곱·나눗셈을 새 파형으로 그린다.

AI에게:

> 지금 CH1 파형을 REF1에 저장해서 보여줘.

```json
scope_ref_math {"copy_to_ref": [1]}
```

> REF 다 숨겨줘. / REF 전부 지워줘.

```json
scope_ref_math {"show_refs": []}
scope_ref_math {"clear_refs": "all"}
```

> CH1에서 CH2를 뺀 MATH 파형을 보여줘.

```json
scope_ref_math {"math": "a-b", "math_a": "ch1", "math_b": "ch2"}
```

값: `math`는 `"off"`, `"a+b"`, `"a-b"`, `"a*b"`, `"a/b"`. 소스는 `"ch1"`, `"ch2"`, `"ref1"`, `"ref2"`.
`clear_refs`는 `"ch1"`(REF1~4), `"ch2"`(REF5~8), `"all"`.

한 번의 호출 안에서는 지우기 -> 복사 -> 표시 -> MATH 순서로 처리된다.

보게 될 것:

- 응답의 `ref_on`, `math`에 현재 상태.
- 스코프가 STOP이면 "the REF copy holds the last trace on the screen" caveat. 마지막 화면 파형이 복사된다.

### 3.9 측정 카드 (`scope_cards`)

**측정 카드**: 화면 아래에 뜨는 작은 측정값 상자. 앞에 둔 카드가 먼저 보인다. 중요한 것부터 순서대로 준다.
(Scope 화면의 일반 카드 선택은 기존 도구 `scope_measures`가 맡는다.)

AI에게:

> 스펙트럼 화면 CH1 카드는 Peak, THD만 보여줘.

```json
scope_cards {"spectrum_ch1": ["Peak", "THD"]}
```

> 주파수 응답 화면 카드는 -3dB, Q, Peak 순서로.

```json
scope_cards {"frequency_response": ["-3dB", "Q", "Peak"]}
```

> Scope 화면 CH1 카드가 REF1을 재게 해줘.

```json
scope_cards {"ch1_source": "REF1"}
```

카드 이름(대소문자 무시):

- `spectrum_ch1` / `spectrum_ch2`: `Peak`, `Level`, `THD`, `Noise`
- `spectrum_view`: `RBW`, `Span`, `Center`, `Time`, `Capture`
- `frequency_response`: `Level`, `-3dB`, `BW`, `Peak`, `Q`, `Ph45`, `Ph90`, `Ph180`, `Sweep`, `Thru`
- `ch1_source`: `CH1`, `REF1`~`REF4` / `ch2_source`: `CH2`, `REF5`~`REF8`

빈 목록 `[]`은 카드 없음이다. 같은 이름을 두 번 쓰면 오류다.

### 3.10 CAN FD 아이 다이어그램 (`scope_canfd_eye_*`)

용어:

- **CAN / CAN FD**: 자동차에서 많이 쓰는 통신 버스. 두 선 CANH, CANL의 전압 차이로 0과 1을 보낸다.
  CAN FD는 데이터 구간을 더 빠른 속도로 보낸다(중재 구간 = nominal, 데이터 구간 = data).
- **아이 다이어그램(eye diagram)**: 수많은 비트를 한 비트 길이(UI) 단위로 잘라 겹쳐 그린 그림.
  가운데가 눈처럼 크게 열려 있으면 신호가 깨끗하다.
- **마스크(mask)**: 눈 가운데에 그리는 "들어오면 안 되는" 영역. 파형이 닿으면 hit(위반)으로 센다.
- **UI**(unit interval): 한 비트의 시간.

**주의**: 이 기능은 실제 CAN FD 버스에서 시험하지 않았다(6장). 브랜치 `canfd-ui`부터 터치로도 켜고 설정할 수 있다
(아래 "터치로 쓰기"). 터치 경로는 아직 실제 스코프에서 눌러 보지 않았다.

#### 순서

1단계. 프로브 연결: CH1을 CANH, CH2를 CANL에. 두 채널 같은 프로브 배율. 0.5~1 V/div 정도.

```json
scope_set_channel {"channel": "CH1", "enabled": true, "volts_per_div": 1}
scope_set_channel {"channel": "CH2", "enabled": true, "volts_per_div": 1}
scope_set_trigger {"total_samples": 16000}
```

2단계. 아이 설정. AI에게:

> CAN FD 아이 설정해줘. 중재 500 kbit/s, 데이터 2 Mbit/s, 차동 측정, 데이터 구간을 봐줘.

```json
scope_canfd_eye_config {"defaults": true, "probe": "diff", "nominal_bps": 500000, "data_bps": 2000000, "phase": "data"}
```

응답의 `suggested_sample_rate`에 권장 샘플링 속도와 비트당 샘플 수가 나온다. 이 값으로 `scope_set_timebase`를 맞춘다.
**Auto setup**(기본 켜짐, 펌웨어 0.4.5부터; 데이터 속도 자동 인식은 0.4.6부터)이 켜져 있으면 이 단계와 1단계의 `scope_set_trigger`는 생략해도 된다(아래 "Auto setup").

3단계. 시작. 스코프가 RUN 상태여야 아이가 쌓인다.

> 아이 다이어그램 시작해줘.

```json
scope_acquisition_control {"action": "run"}
scope_canfd_eye_control {"action": "start"}
```

4단계. 결과 보기.

> 아이 결과 알려줘. / 아이 그림 보여줘.

```json
scope_canfd_eye_result {}
scope_canfd_eye_result {"columns": true}
scope_canfd_eye_image {}
```

5단계. 정리.

```json
scope_canfd_eye_control {"action": "pause"}
scope_canfd_eye_control {"action": "reset"}
scope_canfd_eye_control {"action": "exit"}
```

`action` 값: `"status"`(읽기만), `"start"`, `"resume"`, `"pause"`, `"reset"`(지도·카운터 초기화), `"exit"`(Scope 화면으로).

#### 속도 프리셋 (속도에 따라 같이 바뀌는 값, 펌웨어 0.4.6)

데이터·nominal 속도를 고르면 그 속도에 맞는 값이 한꺼번에 적용된다. 따로 바꾸지 않으면 그대로 깨끗한 아이가 나오도록 한 시작값이다.
아래 값은 **엔지니어링 시작값이며 ISO 11898·CiA 601 원문과 대조하지 않았다**([미검증]). 신호가 들어온 뒤에는 결과의 사용 가능 구간·권장 샘플 포인트(`sp_rec`)가 기준이다.
전압 값(임계값, 히스테리시스, 밴드, 범위, 마스크 중심·높이)은 속도가 아니라 프로브와 Auto setup이 잰 레벨로 정해지므로 프리셋에 없다. 수집 필터는 Auto setup이 끈다. 눈 폭 판정 한계라는 별도 설정은 없고 마스크가 그 역할이다.

| 데이터 속도 | 1 UI (200 MS/s) | 데이터 샘플 포인트 | 구간 허용 비율 | 마스크 반폭 | 마스크 모서리 |
|---|---|---|---|---|---|
| 1 Mb/s 이하 (nominal만이면 nominal 기준) | 200 샘플 | 80 % | 1000 ppm | 15 % | 5 % |
| 2 Mb/s | 100 | 75 % (예전 고정 기본값) | 1000 ppm | 15 % | 5 % |
| 4 Mb/s | 50 | 70 % | 1500 ppm | 13 % | 4.5 % |
| 5 Mb/s | 40 | 70 % | 2000 ppm | 12 % | 4 % |
| 8 Mb/s | 25 | 65 % | 3000 ppm | 10 % | 3 % |

nominal 샘플 포인트는 125k~1M 모두 80 %다. 사이 값(예: 2.5 Mb/s, 3.2 Mb/s)은 가장 가까운 칸(1.5 / 3 / 4.5 / 6.5 Mb/s 경계)을 쓴다.
근거(모두 [미검증]): 송수신 지연은 시간으로 고정이라 UI가 짧을수록 비트의 더 큰 부분을 차지하므로 샘플 포인트를 앞당긴다. 30 MHz 프런트엔드의 상승 시간(약 12 ns)은 1 Mb/s UI의 1 %지만 8 Mb/s UI의 10 %라서 에지에 걸리는 샘플이 늘어 허용 비율을 키우고 마스크를 좁힌다.

- **직접 바꾼 값은 지켜진다**: 프리셋과 다른 값(수동)은 속도를 바꿔도 그대로 두고, 프리셋과 같은 값만 새 속도의 프리셋을 따라간다. 별도의 플래그는 없다(프리셋과 다른가가 곧 수동). 설정 화면은 수동인 줄 값 뒤에 `(hand)`를 붙인다(Sample point 줄, Mask 줄). MCP는 응답의 `preset.by_hand`에 값과 프리셋 값을 낸다.
- **미리보기**: 설정 화면에서 Nominal / Data rate 줄을 -/+ 하면 먼저 확인 창이 뜬다(`Preset for 500 kb/s / 8 Mb/s`: 샘플 포인트 / 허용 비율 / 마스크 폭 / 수동이라 그대로 둘 항목). Apply를 누르면 속도와 값이 한 번에 적용되고 지도·카운터가 지워진다. Cancel이면 아무것도 바뀌지 않는다. 바뀌는 값이 없으면(125k -> 250k 등) 창 없이 바로 적용한다.
- **Eye defaults**: 지금 고른 속도(nominal/data)는 그대로 두고 나머지를 프로브 모드의 기본값과 그 속도의 프리셋으로 되돌린다(수동 표시 모두 해제, 지도·카운터 지움, 확인 창 유지). 데이터 속도의 "직접 정함" 표시도 풀려 다음 시작에서 Auto setup이 버스 속도를 다시 맞춘다. (예전에는 속도도 2M으로 돌아가 8M 버스에서 불일치가 다시 생겼다.) 속도까지 바꾸려면 속도 줄을 직접 고른다.
- **Eye defaults는 Auto setup을 다시 돌린다(펌웨어 0.4.20)**: 아이가 켜져 있는 동안(실행 중이든 일시정지든) Eye defaults를 누르거나 MCP `scope_canfd_eye_config {"defaults": true}`를 보내면, 설정을 기본값으로 되돌린 뒤 Auto setup이 처음 시작할 때처럼 다시 돈다. 상태가 `PRESET | MEASURING`이 되어 레벨(문턱·히스테리시스·밴드·범위), 데이터 속도, phase(data), 트리거 레벨을 다음 캡처에서 버스로 다시 맞춘다. 실행 중이면 획득 프리셋(필터 끔, 긴 레코드, 트리거 Auto, 200 MS/s)도 다시 적용하므로 트리거 모드를 Normal로 바꿔 두었어도 Auto로 돌아온다. 일시정지 중이면 획득은 건드리지 않는다. 예전(0.4.19)에는 설정만 기본값(nominal phase, 700 mV)으로 돌아가고 Auto setup은 멈춘 채여서, 5 Mb/s 버스에서 데이터 에지가 닫힌 눈(폭 0.000 UI, margin -95 %, `N/A - rate mismatch`)으로 접혔고, 종료 후 다시 시작해야 제대로 되었다. 같은 요청에 레벨·범위·속도·phase가 함께 있으면 그것은 직접 정한 값이므로 다시 맞추지 않는다. Auto setup을 꺼 둔 경우는 꺼진 채 두고, 아이가 꺼져 있을 때의 기본값은 설정만 바꾼다(다음 시작이 Auto setup을 켠다). 스코프 실기에서는 확인하지 않았다.
- **Auto setup의 데이터 속도 추정**도 같은 경로로 프리셋을 적용한다: 추정 -> 표준 속도에 맞춤 -> 속도와 프리셋 일괄 적용 -> 지도·카운터 지움(수동 값은 그대로).
- **MCP**: `scope_canfd_eye_config {"data_bps": 8000000}`만 보내도 의존 값이 프리셋으로 채워진다. 응답의 `preset`에 `values`(지금 값), `applied`(이번 호출이 바꾼 값 `[전, 후]`), `by_hand`가 나온다. 항목별 복원: `restore_preset: ["sample_point_data_pm", ...]` 또는 `["all"]`(다른 설정은 그대로). 항목 이름: `sample_point_nominal_pm`, `sample_point_data_pm`, `sp_tolerance_ppm`, `mask_half_width_pm`, `mask_corner_pm`. 설정 화면에는 항목별 복원 버튼이 없다(자리가 없음): 화면은 전체 Eye defaults, 항목별은 MCP.

#### Auto setup이 마스크와 phase도 맞춘다 (펌웨어 0.4.7)

실기 확인(0.4.6, 8 Mb/s BRS 버스, 레일 0.1/0.8/1.9/2.3 V): Auto가 임계값 1.20 V를 잡았는데 마스크가 기본 중심 700 mV, 반높이 300 mV(0.4~1.0 V) 그대로여서 0.8 V 중간 레일에 걸려, 눈이 활짝 열렸는데도 파형 294개 중 293개가 FAIL이었다. 그래서:

- **마스크**: 사용자가 손대지 않은 마스크는 레벨을 잡을 때 같이 맞춘다. 중심 = 측정된 임계값(두 레일의 가운데), 반높이 = 측정된 진폭의 15 %(최소 10 mV). 이 버스는 1.20 V 중심, 반높이 330 mV(0.87~1.53 V)가 되어 두 레일을 피한다. 모양, 마진, 폭, 모서리는 그대로다.
- **손댄 마스크는 유지**: 마스크 중심이나 반높이를 기본값에서 직접 바꾸면(MCP `mask_centre_mv` / `mask_half_height_mv`) "수동"이 되어 Auto는 값을 바꾸지 않고 맞지 않으면 경고만 한다(`mask does not fit`). 기본값으로 되돌리거나 Eye defaults를 누르면 다시 Auto 몫이고, 다음 start에서 다시 맞춘다. 수동 표시는 CFG 플래그(byte 53 bit 2, 읽기 전용)라서 MCP, 터치, 시뮬레이터가 같은 상태를 본다. 설정 화면 Mask 줄은 수동이면 `(hand)`.
- **Phase**: Auto가 데이터 속도를 버스에서 확인한 뒤(추정 = 설정값이거나 Auto가 바꾼 경우)에는 phase가 아직 nominal이고 직접 고른 적이 없으면 data로 바꾼다(지도·카운터를 새로 시작). 추정 실패, 신호 없음, 직접 정한 속도가 버스와 다른 경우에는 그대로다. phase를 직접 고르면(MCP `phase`, Phase shown 줄; CFG byte 53 bit 3) 유지된다. Eye defaults는 둘 다 Auto 몫으로 되돌린다.
- **화면 한 줄**: `Auto setup: Th 1.20 V, hyst 0.22 V, trigger set, data 8M (auto), phase data, mask auto` (한 줄에 안 들어가면 `trigger set`을 뺀다).
- **nominal 눈이 거의 비는 이유**(BRS 버스): 데이터 속도로 넘어가는 프레임에서는 첫 데이터 간격 앞쪽과 마지막 뒤쪽의 에지만 nominal로 치고, nominal 구간은 에지 3개 이상이 필요하며 앞쪽은 첫 에지 앞에 nominal 8비트(500 kb/s에서 16 us) 넘는 idle이 보여야 하는데 Auto의 pretrigger 1500샘플(7.5 us)로는 보일 수 없고, 뒤쪽(ACK, EOF)은 에지가 모자란다. 그래서 BRS 프레임만 흐르면 nominal 파형은 거의 0이다(classic 프레임이 섞이면 채워진다). (펌웨어 0.4.9부터 프리트리거가 nominal 8비트를 넘게 늘어 앞쪽 idle이 보인다.)

#### Auto 프리트리거 확대와 속도 감시 (펌웨어 0.4.9)

프로토콜은 그대로다(1.37). 실기 확인 두 건에서 나온 변경이다.

- **프리트리거가 nominal 속도를 따른다**: Auto 프리셋의 트리거 앞 샘플 수가 고정 1,500에서 "nominal 8비트 + 16샘플"(200 MS/s, 짝수, 최대 8,192)로 바뀐다. 실기(500 kb/s classic 버스)에서 1,500은 프레임 시작이 잘려 고스트 에지가 생기고 마스크 히트가 8~9개 났고, 3,200(= 16 us = nominal 8비트 idle)에서는 0이었다. 엔진은 첫 에지 앞에 nominal 8비트를 **넘는** idle이 있어야 프레임 시작으로 치므로 정확히 8비트가 아니라 16샘플(80 ns)을 더했다(500 kb/s에서 3,200이 아니라 3,216).

  | nominal | 프리트리거(샘플) | 트리거 뒤 부분 |
  |---|---|---|
  | 125 kb/s | 8,192 (상한, 8비트는 12,816이 필요) | 8,190 |
  | 250 kb/s | 6,416 | 9,966 |
  | 500 kb/s | 3,216 | 13,166 |
  | 1 Mb/s | 1,616 | 14,766 |
  | 2 Mb/s | 816 | 15,566 |

  125 kb/s는 기록(16,382샘플) 한계 때문에 idle이 약 5비트까지만 보인다(이전 0.9비트보다는 늘었다). 프리셋은 꺼진 상태에서 시작할 때 한 번만 적용되므로 사용자가 나중에 바꾼 프리트리거는 덮어쓰지 않고, Auto setup을 끄면 건드리지 않는다.
- **실행 중 데이터 속도 재추정(속도 감시)**: Auto가 5 Mb/s로 맞춘 뒤 버스가 8 Mb/s로 바뀌면 이전에는 눈이 5M 격자에 접혀 `Bit rate off: fixed clock used`, TIE 1.6 us, 마스크 히트 18만 개가 났다. 이제는 첫 결정 뒤에도 캡처 2번에 1번씩 같은 방식(1·2·4·5·8 Mb/s, 5 % 이내)으로 다시 재서, 설정과 다른 표준 속도가 **2번 연속** 나오면 바꾼다(한 번 튀는 값은 무시). 바꾼 뒤 8캡처는 쉰다.
  - 데이터 속도를 직접 정하지 않았다면(`rate_hand` 0): 시작할 때와 같은 경로로 새 속도를 적용하고(그 속도의 프리셋, phase data) 지도·카운터를 새로 시작한다. 화면 한 줄은 `re-estimated data 8M (auto)`(88자에 맞추려고 `trigger set`은 뺀다).
  - 직접 정했다면: 바꾸지 않고 주황 경고 `bus rate differs, kept`만 띄운다. 버스가 다시 설정 속도와 맞으면 경고가 사라진다.
  - 눈 화면 경고 문구는 `Bit rate off: fixed clock used; check the data rate`로 바뀌었다(조건은 같다).
  - 한계: 속도가 섞인 버스(여러 데이터 속도)는 결정이 안 나서 처음 속도를 유지한다. 표준 속도(1·2·4·5·8M) 밖으로 바뀌면 따라가지 못한다. classic만 흐르는 버스(데이터 구간 에지 없음)나 Auto setup 끔은 감시하지 않는다. 새 속도를 읽는 데 데이터 구간 에지 약 64개가 필요하다.
  - 테스트: 버스 5 → 8 → 2 → 5 Mb/s를 한 번의 실행에서 따라가는지(C 호스트 테스트, Python 시뮬레이터, C와 Python 일치).
- **Glow 커널 A/B 도구**(펌웨어 변경 없음): `mcp/tools/glow_ab.py`가 실제 8M 긴 선 캡처 300개를 접어 같은 지도에 여러 번짐 커널을 칠해 비교한다. 결과(비교 시트, 확대, 표, 비용 추정, 권장)는 `docs/plans/glow-ab/`.
- **실기 확인 필요**: 500 kb/s·1 Mb/s에서 트리거 메뉴의 프리트리거 값과 nominal 눈의 고스트 히트 0, 실제 5M → 8M 전환에서 한 줄이 `re-estimated`로 바뀌고 지도가 새로 시작하는지, 직접 정한 속도에서 `bus rate differs, kept`가 뜨는지.

#### 신호 품질 배지와 상세 창 (펌웨어 0.4.13, 프로토콜 1.38)

아이 화면 오른쪽 위에 한 줄짜리 **배지**가 항상 보인다. 예: `GOOD - Margin +35%`, 100개 미만에서는 `Prov. WARN - Width 0.62 UI`(Prov. = provisional,
잠정), 아직 파형이 없으면 `Quality --`. 버튼 줄의 **Quality** 버튼(Reset과 Setup 사이)을 누르면 상세 창이 열리고, 창을 한 번 누르면 닫힌다.
표시만 바뀐다: PASS/FAIL 판정, 카운터, 지도, Classic 골든 해시는 그대로다. 설정 저장 레코드(SD 709)에는 아무것도 새로 저장하지 않는다
(상세 창 켬/끔과 직접 바꾼 기준값은 RAM에만 있고 재시작하면 기본으로 돌아간다).

**등급**은 신호등 3단계(GOOD / WARN / BAD)이고 **가장 나쁜 지표**로 정해진다. 어느 지표가 등급을 정했는지 배지와 상세 창(`>` 표시)에 나온다.
한계 근처에서 깜박이지 않도록 지표마다 히스테리시스가 있다(좋아지려면 한계를 조금 넘어야 하고, 나빠지는 것은 바로 반영).
테스트한 파형이 100개 미만이면 잠정(provisional)이라고 표시한다. 상세 창에는 파형 수와 마스크 실패 파형 비율(분모 포함)도 나온다.

| 지표 | 뜻 | GOOD | WARN | 비고 |
|---|---|---|---|---|
| Mask margin (마스크 여유, %) | 설정한 마스크를 몇 % 키워도 첫 hit이 안 나는가. 음수면 이미 hit | >= +20% | >= 0% | 화면은 `+100%+`까지만 표시 |
| Eye width (눈 폭, UI) | 사용 가능한 샘플 포인트 구간의 폭 | >= 0.80 UI (**8 Mb/s 이상은 >= 0.75 UI**) | >= 0.60 UI | 8 Mb/s의 0.75는 사용자 지정 |
| Eye height (눈 높이) | 눈 높이 / 측정한 진폭 | >= 70 % | >= 50 % | Auto setup이 레벨을 잰 경우만 |
| TIE pk-pk | 에지 시간 흔들림의 최대-최소, % UI (괄호 안은 ns) | <= 20 % UI | <= 35 % UI | 작을수록 좋음, 에지 20개 이상 필요 |

**`[미검증]` 권장 기준이다.** 위 한계는 표준 문서나 적합성 시험에서 가져온 값이 아니라, 8 Mb/s 긴 선(300 캡처)과 2 Mb/s 종단 1개(40 캡처)의 실제 캡처와
사용자 지정 0.75 UI를 보고 정한 시작값이다. 한 표(eye_core.c의 `qcrit_table`)에 모여 있고, UI 또는 진폭 대비 %로 정의했으므로 속도가 바뀌어도 같은 값을 쓴다
(눈 폭만 8 Mb/s 이상에서 0.75 UI). 사용자가 바꾼 값은 화면과 결과에 `(hand)` / `criterion: "hand"`로 표시된다.
등급에 넣지 않는 것: 비트 속도 편차(ppm), 오버슈트, 상승 시간 단독, 배스터브·BER.

상세 창에는 등급과 별개로 **참고 정보**(등급에 영향 없음)가 있다:

- **레벨**: Dominant / Recessive 전압(mV)과 진폭. 차동 프로브에서 dominant가 1.5~3.0 V 안이면 `inside`, 밖이면 경고 문구만 붙는다.
  이 범위는 `[미검증]`(ISO 11898-2 원문과 대조하지 않았고 종단에 따라 달라진다). 등급에는 쓰지 않는다.
- **에지 모양**(Rec>Dom 상승 / Dom>Rec 하강을 따로): 10-90 % 상승 시간(ns, % UI), 반사 계단 여부(첫 계단 %, 평탄 구간 ns), 추정 반사 거리.
  고립된 에지 주변 80샘플을 전압 64칸 히스토그램에 모아 열마다 중앙값을 본다. 첫 계단이 진폭의 90 % 미만에서 15 ns 이상 평평하면 계단이 있다고 본다.
  **추정 반사 거리는 평탄 구간 / 10 ns × 1 m(왕복, 약 5 ns/m 가정)이며 버스 길이가 아니다.**

실제 캡처에서 나온 값(오프라인, 같은 코드; Auto 마스크 = 진폭의 15 %):

| 데이터 | 등급 | 마진 | 폭 | 높이 | TIE | dominant | 반사 계단 (Rec>Dom / Dom>Rec) |
|---|---|---|---|---|---|---|---|
| 8 Mb/s 긴 선, 캡처 300개 | GOOD | +20 % | 0.857 UI | 89 % | 13.1 % UI (16.4 ns) | 2.35 V | 83 % / 60 ns, 69 % / 70 ns |
| 2 Mb/s 종단 1개, 캡처 40개 | 잠정 WARN | +16 % | 0.841 UI | 95 % | 14.5 % UI (72 ns) | 2.99 V | 64 % / 65 ns, 35 % / 70 ns |

8 Mb/s는 마진이 +20 %로 GOOD 한계(+20 %)에 거의 붙어 있다(Auto 마스크가 진폭의 15 %일 때). 마진은 **내가 설정한 마스크 기준**이므로 마스크를 바꾸면 값이 달라진다.
TIE pk-pk는 가장 튀는 에지 하나에 지배된다(2 Mb/s 종단 1개의 72 ns는 한두 에지의 값).

MCP: `scope_canfd_eye_result`의 `quality`(등급, `provisional`, `deciding_metric`, 지표별 값·등급·기준·`criterion: hand`, `levels`, `waveforms`,
`reflection_info`, `overlay`), `scope_canfd_eye_config`의 `quality_overlay` / `quality_criterion`(+ `quality_good`, `quality_warn`) / `quality_defaults`.

```json
scope_canfd_eye_config {"quality_overlay": true}
scope_canfd_eye_config {"quality_criterion": "eye_width", "quality_good": 0.75, "quality_warn": 0.6}
scope_canfd_eye_config {"quality_defaults": true, "quality_overlay": false}
scope_canfd_eye_result {}
```

- **한계(솔직하게)**: 기준값은 위에 적은 대로 미검증이다. 마진은 설정한 마스크에 의존한다. 눈 높이와 레벨은 Auto setup이 잰 레벨이 있어야 하고(Auto를 끄면 판정하지 않음),
  100개 미만은 잠정이다. 반사 거리는 5 ns/m 가정이다. 시뮬레이터는 링잉·잡음을 넣은 합성 신호라 실제 반사를 재현하지 않는다.
  상승 시간 라벨(10-90 % ÷ UI: 15 % 미만 좋음, 30 % 초과 나쁨)은 참고용이며, 사용자의 손계산(2 Mb/s 13 %, 8 Mb/s 52 %, 약 65 ns)과는 우리 측정(8 Mb/s 78-89 ns)이
  맞지 않았다(10-90, 20-80, CH1만, 에지별 모두 시도). 원인을 못 찾았으므로 등급에 쓰지 않는다.
- **실기 확인 필요**: 배지 위치(범례 `N hits` 글자와 안 겹치는지), Quality 버튼과 상세 창의 글자 크기·읽기 쉬움, 버튼 줄과 SP 라벨을 가리지 않는지, 실제 버스에서
  GOOD/WARN/BAD가 직관과 맞는지(특히 기준값), 터치로 열고 닫기, 1 kHz 사각파 같은 비CAN 신호에서의 표시.

#### 현장 설치 점검: 신호 없음 N/A, 선 레벨·공통모드, 이벤트 로그, 힌트 (펌웨어 0.4.19, 프로토콜 1.42)

- **목적**: CAN FD 버스를 현장에 설치할 때, 측정 지점에서 버스가 물리적으로 건강한지, 아니라면 원인이 무엇일 가능성이 큰지(종단, 배선, 접지·전원 잡음, 스텁, 잘못된 속도), 가끔 생기는 고장까지 본다. 고급 분석은 범위 밖이다.
- **등급과 무관(정보 전용)**: 아래 2~5번은 GOOD/WARN/BAD, 마진, 마스크, 판정, 기존 값 어느 것도 바꾸지 않는다. **하나만 예외**: 1번은 잘못된 등급을 고친다. 임계값마다 출처 태그가 있다. **[2016]** ISO 11898-2:2016(원문 표 2, 5, 8을 직접 확인), **[meas]** 이 벤치의 측정, **[fw]** 펌웨어 휴리스틱.
- **1. 신호 없음은 BAD가 아니라 N/A**: 에지가 2개 미만이거나 진폭(최대-최소)이 0.9 V 미만(차동, 표 8 [2016]; 단일 채널은 0.4 V [fw])인 캡처가 **연속 32개**면 유효성 게이트가 닫힌다. 배지 `N/A - no signal`, 등급 없음. 신호가 있는 캡처 하나로 다시 열린다(히스테리시스).
  꺼진 버스(8M)는 전에 BAD였고, 속도를 잘못 잠근 5M 세트는 나쁜 버스처럼 등급이 매겨졌다. 이제 꺼진 버스는 N/A(no signal), 속도 불일치는 N/A(rate mismatch)다. 사이에 프레임이 하나라도 있으면 세기가 처음부터 다시 시작하므로, 가끔만 트래픽이 있는 버스는 N/A가 되지 않는다.
- **2. 열성 비트 폭을 비트 복원으로**: 엔진의 비트 복원이 **정확히 열성 1비트**로 해석한 구간만 센다(하강 에지와 한 비트 뒤의 상승 에지가 둘 다 비트 격자 위). 전에는 폭이 0.5~1.5 비트인 펄스를 모두 세서, 긴 선의 8M에서 2비트 펄스(첫 반사의 평탄 구간이 늘린 것)까지 1비트로 셌다.
  `not_reached` = 차동이 0.5 V 아래로 내려가지 못한 1비트 수(폭은 재지 않는다). 6.30 m 8M: 183.2 ns(n 1783) -> 55.9 ns(n 3658, 50.7~59.4). 나머지 다섯 세트(152 cm 2M/5M/8M, 6.30 m 2M/5M)는 값이 같다.
- **3. CAN_H / CAN_L 레벨과 공통모드**: 차동의 상태(지배 / 열성)별로 CAN_H, CAN_L, 공통모드(CAN_H + CAN_L) / 2의 평균·최소·최대·p5·p95를 mV 해상도로. 에지와 그 뒤 링잉을 피하려고 에지에서 비트의 1/4(최소 2샘플) 이상 떨어진 샘플만 쓴다. 상태마다 256샘플부터 표시.
  ISO 범위는 **힌트로만**: 열성 CAN_H·CAN_L 2.0~3.0 V(표 5), 지배 CAN_H 2.75~4.5 V, CAN_L 0.5~2.25 V(표 2, RL 50~65 옴). 평균이 범위 밖으로 0.1 V를 넘으면 `OUT H` / `OUT L` 표시. 단일 채널 프로브는 `n/a (single-ended)`.
  **절대 정확도는 한계가 있다**: 영점 오차가 몇 코드, 10X 프로브에서 코드당 약 36 mV이므로 수십 mV에서 약 0.1 V까지. 범위 한계에서 0.1 V 안쪽의 레벨은 결함의 증거가 아니다.
- **4. 간헐 고장 이벤트 로그**: 16개(최신이 위). 이벤트 = 마스크 히트가 있는 캡처, 신호가 있다가 신호 없음 게이트가 닫힌 순간, 급격한 레벨 변화(지배 차동 또는 공통모드가 지금까지 센 값에서 250 mV 이상 이동, [meas] 정상 세트는 60 mV 미만). 이벤트마다 리셋 후 시간(s), 캡처 번호, 히트, 최악 마진, 지배/열성 진폭, 공통모드.
  첫/마지막 이벤트 시각과 총 개수도 유지. 히트가 가장 많은 캡처의 원본 기록(2채널 x 16384샘플)을 하나 보관하고 MCP `scope_canfd_eye_worst_capture`로 읽는다. 카운터 리셋과 함께 지워진다. 화면 2쪽에 `Events N, first t=..s, last t=..s`.
- **5. 설치 점검 힌트(최대 4줄, 심한 것부터, 임계값마다 출처 태그)**. **힌트는 가능한 원인을 가리키는 것이지 판정이 아니다.**

| 코드 | 조건 | 임계값 (출처) | 스코프 화면 문구(영어 ASCII) | 뜻 |
|---|---|---|---|---|
| `no_signal` | 게이트 no signal | 32캡처, 0.9 / 0.4 V ([2016] / [fw]) | `[fw] No signal: bus off or idle, probes off the bus, wrong channel` | 버스가 꺼졌거나 쉬는 중, 프로브가 버스에서 빠짐, 채널이 틀림 |
| `rate_mismatch` | 게이트 RATE 또는 NODATA | 기존 게이트 [fw] | `[fw] Bit rate does not fit the bus: check the nominal / data rate` | 공칭/데이터 속도 설정이 버스와 안 맞음 |
| `lines_swapped` | 뒤집힌 샘플 256개 이상, 지배 샘플보다 많음 | VDiff <= -0.9 V [2016] | `[2016] CAN_H reads below CAN_L: probes or CH1 / CH2 swapped` | 프로브 또는 CH1 / CH2가 바뀜 |
| `line_level` | 평균이 ISO 범위 밖 + 0.1 V | 표 2 / 표 5 [2016], 허용 [fw] | `[2016] A line level is outside the ISO range (see OUT above)` | 어느 선의 레벨이 ISO 범위를 벗어남(위의 OUT 표시) |
| `termination_high` | 지배 CAN_H - CAN_L이 2700 mV 이상 | 종단 2개 2.38 V와 1개 제거 2.97 V의 중간 [meas]; 표 2 최대 3.0 V | `[meas] Dominant 2.98 V, 2.4 V expected: a termination missing?` | 종단 저항이 하나 빠졌을 수 있음 (2.4 V는 이 벤치 값) |
| `load_heavy` | 지배 차동이 2000 mV 미만 | 표 2 공칭 2.0 V(최소 1.5 V) [2016] | `[2016] Dominant X V under 2.0 V: extra termination or heavy load?` | 종단이 더 붙었거나 부하가 무거움 |
| `common_mode` | 한 상태의 공통모드 p5~p95가 200 mV 이상, 또는 두 상태의 공통모드가 250 mV 이상 차이 | 정상 40~100 mV, 잡음 세트 300 mV; 정상 이동 60 mV 미만 [meas] | `[meas] Common mode noisy or shifted: ground / supply noise, stub` | 접지·전원 잡음, 스텁 |
| `reflection_step` | 기존 Rec>Dom 반사 계단이 진폭의 10 % 이상이고 2 Mb/s 이하에서 추정 거리 3.0 m 이상 | 100 per mille [fw]; 3.0 m [meas](152 cm 정상 선이 1.5 m로 나온다) | `[fw] Reflection step at ~6.3 m: stub or unterminated branch?` | 스텁 또는 종단 안 된 가지(거리는 2 Mb/s 이하에서만) |
| `events` | 이벤트 1개 이상 | [fw] | `[fw] Events logged: the fault comes and goes (loose contact?)` | 고장이 왔다 갔다 함(접촉 불량?) |

- **화면**: Quality 버튼이 꺼짐 -> 1쪽(기존 창, 제목줄 오른쪽에 회색 `1/2`) -> 2쪽 `Install check`(`2/2`) -> 꺼짐으로 돈다. 아래 버튼 줄은 그대로. 2쪽은 같은 패널(427 x 278)에 지배/열성 선 레벨, 공통모드, ISO 범위, 정확도 안내, 열성 폭 세부, 이벤트 요약, 최악 캡처, 힌트(앰버, 출처 태그 포함). 스코프 글꼴에는 한글이 없어 화면 문구는 영어 ASCII이고 한국어는 이 문서에만 있다.
- **와이어/MCP**: EYE_GET_QUALITY 160 -> 664바이트(뒤에 추가), 게이트 7 = no signal, EYE_SET_QUALITY overlay 2 = 2쪽, EYE_READ_MAP what 2 = 최악 캡처. `scope_canfd_eye_result`의 `quality.lines`, `quality.events`, `quality.install_check`, `quality.install_hints` [{code, text, basis}], `recessive_width.not_reached`; `scope_canfd_eye_config`의 `quality_overlay` 0 / 1 / 2; 새 도구 `scope_canfd_eye_worst_capture`. 1.42 미만 펌웨어는 `n/a`와 fw 0.4.19를 가리키는 이유를 돌려준다.
- **오프라인 값(실제 캡처, 같은 코드)**: 152 cm 선(2M/5M/8M): 지배 H 3.96 / L 1.61 V(차동 2.34~2.35), 열성 H 2.78 / L 2.70 V, 공통모드 지배 2.79 / 열성 2.74 V, 퍼짐 80~100 mV, 힌트 없음, 이벤트 0. 6.30 m: 비슷하고, 2M에서만 `reflection_step`(정상 긴 선에서도 뜬다; 2 Mb/s 초과에서는 계단을 검출하지 않아 뜨지 않는다. 최초 빌드는 5M·8M에서도 정상 버스에 떴고 실기에서 발견해 push 전에 고쳤다). 종단 1개 2M: 지배 H 4.28 / L 1.30 V(차동 2.98 V) `termination_high`. 꺼진 버스 8M(44개): `N/A - no signal`, 힌트 `no_signal`. 정상 8M 뒤 꺼진 기록 40개: `N/A - no signal` + 이벤트 1(no_signal). 속도 잠금 5M: `N/A - rate mismatch`.
- **화면 그림(호스트 렌더, 실제 패널이 아님)**: `docs/plans/quality-shots/install_0.4.19_{2M_152cm, 8M_630cm, 2M_oneterm, 8M_nosignal}_page{1,2}.png`.
- **한계와 실기 확인 필요**: **패널과 버스에서 하나도 확인하지 않았다**(전부 기록된 캡처로 호스트에서). 패널의 글꼴·배치·터치 순환, 다른 케이블·트랜시버에서의 임계값([meas]는 한 벤치, 한 케이블의 값이라 표준이 아니다), 뒤집힘·공통모드 이동 규칙을 실제 고장에서 본 적 없음. `reflection_step`은 정상 긴 선에서도 뜬다. ISO 범위는 표준의 시험 부하에서의 송신 출력 규격이라 버스 노드가 그 회로는 아니다. ISO 11898-2:2024판은 읽지 않았다. 근거 문서: `docs/plans/canfd-eye-render.md` 24장.

#### Study 페이지: 스코프 화면에서 읽는 CAN / CAN FD 물리계층 안내 (펌웨어 0.4.18, 프로토콜 변경 없음)

- **무엇**: 아이 화면을 읽는 데 필요한 물리계층 지식(우성/열성 판정 기준, 송신·수신 전압, 비트 타이밍, 케이블·종단, 아이 마스크, 품질 창의 지표, 출처)을 **스코프 화면 위의 9페이지 글**로 넣었다. 스코프를 떠나지 않고 읽는다.
- **여는 곳**: 아이 화면 -> **Setup** -> 설정 화면 맨 아래, **Eye defaults** 오른쪽의 **Study** 버튼(이미 있던 빈자리라 아이 화면의 버튼 줄과 어떤 행도 건드리지 않는다). 아이 화면 자체는 한 픽셀도 바뀌지 않았다.
- **조작**: 아래 **Prev / Next**로 페이지를 넘기고 **Close** 또는 오른쪽 위 **Back**으로 닫는다. 첫 페이지의 Prev와 마지막 페이지의 Next는 회색이고 눌러도 아무 일도 없다(돌아 넘어가지 않고 끝에서 멈춘다). 가운데에 `3 / 9` 같은 쪽 번호가 보인다. 닫으면 설정 화면으로 돌아오고, 다음에 열면 마지막에 본 페이지부터 보인다. 설정은 아무것도 바꾸지 않는다. MCP 명령이 오면 다른 화면처럼 Back을 누른 것으로 처리된다.
- **글꼴(중요)**: 스코프 펌웨어의 글꼴(13·16·24 px)은 ASCII와 Latin-1뿐이고 **한글 글리프가 없다**. 그래서 스코프 화면의 글은 **영어(ASCII)**이고, **이 문서가 같은 내용의 한글판**이다. 아래 표의 각 줄이 화면의 한 줄이다. MCP에는 복사본을 두지 않았다(프로토콜 변경 없음).
- **출처 태그(줄 오른쪽 끝)**: 표준의 말과 관행을 구별하라고 줄마다 붙였다. 색은 화면의 색이다.

| 태그 | 뜻 | 화면 색 |
|---|---|---|
| `[2016]` | ISO 11898-2:2016(E)를 1차 원문에서 직접 읽은 값 (Table 2, 3, 5, 6, 8, 9, 12~14, Figure 5, 적용 범위) | 초록 |
| `[1999]` | ISO/CD 11898-2 1999년 9월 위원회 초안(폐기·대체됨)에만 있는 값 (케이블·종단·스터브·길이·노이즈 여유) | 주황 |
| `[2nd]` | 2차 출처(트랜시버 데이터시트, 응용노트, Bosch 문서). 표준 본문이 아니라 요약 | 밝은 회색 |
| `[vendor]` | 계측기 제조사(Keysight) 관행 | 분홍 |
| `[meas]` | 이 시험대에서 직접 잰 값 | 청록 |
| `[fw]` | 이 펌웨어의 자체 정의(아이 엔진, 품질 창, 라벨) | 하늘색 |
| `[?]` | 미확인: 출처가 없거나 우리가 정한 값 | 빨강 |

- **내용 규칙**: 화면에는 기준 문서(`can-physical-layer-reference_2026-12-20.md`)의 허용 목록과 최종 원문(ISO 11898-2:2016)에서 확인한 사실만 있고, 그 문서와 펌웨어에 없는 숫자는 하나도 더하지 않았다. 문서 안에서 최종판(G절)이 앞선 절과 다르면 최종판을 따랐다(수신 문턱, 우성이 중재·경부하에서 5.0 V까지 허용되어 3.0 V 초과가 그 자체로 위반이 아님, 열성 출력 -0.5 .. +0.05 V는 오기가 아니라 표의 값, 8 Mbit/s는 ISO 11898-2:2016에 정의 없음, 케이블 임피던스·5 ns/m·종단·40 m·0.3 m는 2016판이 아니라 1999 초안에만 있음, 2016판 본문에는 샘플 포인트도 아이 마스크도 없음).
- **자동 검사**: `host_tests/test_study.c`가 모든 줄이 패널 폭에 들어가는지, 페이지가 본문 영역에 들어가는지, 비 ASCII 문자가 없는지, 사실을 말하는 줄마다 출처 태그가 있는지, 1999 값(5 ns/m, 40 m, 0.3 m, 케이블·종단 값)이 `[2016]`으로 붙지 않았는지, 0.66 c·마스크 가로 크기·데이터 구간 샘플 포인트가 `[?]`인지, Keysight 문장이 `[vendor]`인지를 확인한다.

**1/9 우성, 열성과 차동 전압** (`Dominant, recessive and the differential voltage`)

| 화면 줄 (한글판, 화면에는 영어) | 태그 |
|---|---|
| *논리 상태와 차동 전압* | |
| VDiff = VCAN_H - VCAN_L, 두 선 사이의 전압 | `[2016]` |
| 우성(dominant) = 논리 0: 송신기가 차동 전압을 구동한다 | `[2016]` |
| 열성(recessive) = 논리 1: 송신기가 차동 전압을 구동하지 않는다 | `[2016]` |
| 우성과 열성을 동시에 보내면 버스 값은 우성이다 | `[2nd]` |
| *수신기 판정 (Table 8, 바이어스 활성, 공통 모드 -12 .. +12 V)* | |
| VDiff >= 0.9 V이면 우성으로 읽는다 (범위 +0.9 .. +8.0 V) | `[2016]` |
| VDiff <= 0.5 V이면 열성으로 읽는다 (범위 -3.0 .. +0.5 V) | `[2016]` |
| 0.5 .. 0.9 V는 어느 범위에도 없다: 불확실 구간 | `[2016]` |
| TI, NXP, Infineon 데이터시트도 같은 0.5 / 0.9 V를 준다 | `[2nd]` |
| *송신기, 공칭 (Table 2, 5)* | |
| 우성 VDiff 1.5 / 2.0 / 3.0 V (최소 / 공칭 / 최대), 부하 50 .. 65 ohm | `[2016]` |
| 열성 VDiff -0.5 / 0 / +0.05 V(표에 인쇄된 그대로); CANH, CANL 공칭 2.5 V | `[2016]` |
| *아이 화면에서* | |
| 마스크 금지 구역 0.50 - 0.90 V = 수신기의 불확실 구간 | `[fw]` |

**2/9 송신기 출력 레벨과 부하** (`Transmitter output levels and loads`)

| 화면 줄 (한글판) | 태그 |
|---|---|
| *노드 하나의 우성 출력 (Table 2)* | |
| CANH 2.75 / 3.5 / 4.5 V, CANL 0.5 / 1.5 / 2.25 V (최소 / 공칭 / 최대), 50 .. 65 ohm | `[2016]` |
| 정상 버스 부하에서 VDiff: 1.5 / 2.0 / 3.0 V (50 .. 65 ohm) | `[2016]` |
| 중재 중(RL 2240 ohm): VDiff 최소 1.5 V, 최대 5.0 V | `[2016]` |
| 2240 ohm은 최대 32개 노드가 동시에 우성을 보내는 상황을 모사한다 | `[2016]` |
| 그러므로 부하가 가벼울 때 VDiff가 3.0 V를 넘는 것만으로는 위반이 아니다 | `[2016]` |
| 선택 사항인 확장 부하 45 .. 70 ohm: VDiff 1.4 / 2.0 / 3.3 V | `[2016]` |
| 데이터시트의 최대값은 서로 다르다: 3.0 V (TI, NXP), 2.5 V (Infineon) | `[2nd]` |
| *열성 출력과 대칭 (Table 5, 3)* | |
| CANH, CANL 각각 2.0 / 2.5 / 3.0 V; VDiff -0.5 / 0 / +0.05 V(표에 인쇄된 그대로) | `[2016]` |
| 드라이버 대칭 (VCAN_H + VCAN_L) / VCC = 0.9 .. 1.1 | `[2016]` |
| *이 시험대* | |
| 우성 VDiff: 양쪽 종단 2.38 V, 한쪽 종단 제거 2.97 V | `[meas]` |
| Table 2에는 한쪽 종단을 뗀 경우의 행이 없다 | `[2016]` |
| 품질 창의 우성 1.5 .. 3.0 V 문구는 라벨일 뿐 등급에 쓰지 않는다 | `[fw]` |

**3/9 수신기 문턱과 버스 바이어스** (`Receiver thresholds and bus bias`)

| 화면 줄 (한글판) | 태그 |
|---|---|
| *정적 수신 입력, 바이어스 활성 (Table 8)* | |
| 열성 VDiff -3.0 .. +0.5 V, 우성 VDiff +0.9 .. +8.0 V | `[2016]` |
| 조건: -12 V <= VCAN_L, VCAN_H <= +12 V (공통 모드 범위) | `[2016]` |
| 0.5 .. 0.9 V는 어느 범위에도 없다: 그 구간에는 상태가 지정되지 않는다 | `[2016]` |
| +8.0 V는 여러 노드가 우성을 보내고 접지 이동이 있을 때 나올 수 있다 | `[2016]` |
| 공통 모드 초크나 끝이 열린 스터브가 있으면 음의 VDiff가 나올 수 있다 | `[2016]` |
| *바이어스 비활성, 저전력 모드 (Table 6, 9)* | |
| 수신: 열성 -3.0 .. +0.4 V, 우성 +1.15 .. +8.0 V | `[2016]` |
| 출력: CANH, CANL -0.1 .. +0.1 V, VDiff -0.2 .. +0.2 V | `[2016]` |
| 일반 바이어스: 정상 모드에서 바이어스 활성, 저전력 모드에서 비활성 | `[2016]` |
| *여유* | |
| 초안: 문턱이 노이즈 여유 0.3 V(우성), 0.5 V(열성)를 준다 | `[1999]` |
| 수신기 히스테리시스는 데이터시트마다 다르다: 공통 값 없음 | `[2nd]` |
| *아이 화면에서* | |
| 마스크: 샘플 포인트에서의 0.50 - 0.90 V 띠. 그 안에 든 샘플이 히트 | `[fw]` |

**4/9 CAN FD 데이터 구간의 비트 타이밍** (`Bit timing in the CAN FD data phase`)

| 화면 줄 (한글판) | 태그 |
|---|---|
| *속도와 구간* | |
| ISO 11898-2:2016의 표는 1, 2, 5 Mbit/s까지 다룬다 (Figure 5 범례, Table 13, 14) | `[2016]` |
| 8 Mbit/s는 ISO 11898-2:2016에 정의가 없다 (표도 값도 없음) | `[2016]` |
| nominal(중재) 속도는 1 Mbit/s로 제한된다 | `[2nd]` |
| 데이터 속도는 BRS부터 CRC delimiter까지이고, ACK 슬롯은 nominal 속도다 | `[2nd]` |
| nominal 샘플 포인트는 보통 75 % 근처다 | `[2nd]` |
| 데이터 구간 샘플 포인트: 읽은 출처에 단일 값이 없다 | `[?]` |
| *송신 열성 비트 폭 tBit(Bus), Figure 5* | |
| VDiff에서 잰다: 하강 에지가 500 mV를 지나는 시점부터 상승 에지가 900 mV를 지나는 시점까지 | `[2016]` |
| 1 초과 2 Mbit/s 이하 (Table 13): tBit(Bus) 435 .. 530 ns, TXD 비트 500 ns | `[2016]` |
| 2 초과 5 Mbit/s 이하 (Table 14): tBit(Bus) 155 .. 210 ns, TXD 비트 200 ns | `[2016]` |
| 수신 tBit(RXD) 400 .. 550 ns (2M), 120 .. 220 ns (5M) | `[2016]` |
| 수신 대칭 dtRec = tBit(RXD) - tBit(Bus): -65 .. +40 ns (2M), -45 .. +15 ns (5M) | `[2016]` |
| tBit 한계는 1 Mbit/s 이하에는 정의되어 있지 않다; TXD에서 RXD까지 루프 지연 최대 255 ns | `[2016]` |
| 한계는 RL 60 ohm, C2 100 pF, 10 ns 미만의 TXD 에지 조건의 값이다 | `[2016]` |
| 실제 버스에서 잰 폭은 참고값일 뿐이다 | `[fw]` |

**5/9 케이블, 종단, 스터브, 길이** (`Cable, termination, stub and length`)

| 화면 줄 (한글판) | 태그 |
|---|---|
| *ISO 11898-2:2016에는 없다* | |
| 적용 범위: 물리 매체 의존 부계층(케이블)은 다루지 않는다; 케이블 값 없음 | `[2016]` |
| *ISO/CD 11898-2, 1999년 9월 초안: 대체된 값* | |
| 케이블 임피던스 95 / 120 / 140 ohm (최소 / 공칭 / 최대) | `[1999]` |
| 특정 선로 지연 5 ns/m (공칭) | `[1999]` |
| 종단 저항 100 / 120 / 130 ohm | `[1999]` |
| 버스 길이 최대 40 m, 스터브 최대 0.3 m (1 Mbit/s), 노드 간격 0.1 .. 40 m | `[1999]` |
| *관행* | |
| 버스 양 끝에 각각 120 ohm; 둘을 병렬로 하면 약 60 ohm | `[2nd]` |
| 종단이 없으면 반사가 계단처럼 쌓인다; 계단 하나는 1 m 케이블에서 약 10 ns(왕복) | `[2nd]` |
| 속도계수 0.66 c면 5.05 ns/m: 우리의 가정이며 어느 문서에도 없다 | `[?]` |
| FD 데이터 구간의 속도별 스터브·길이 한계: 찾지 못했다 | `[?]` |
| *이 시험대와 추정값* | |
| 우성 VDiff: 양쪽 종단 2.38 V, 한쪽 종단 제거 2.97 V | `[meas]` |
| 반사 추정 = 계단 폭 / (미터당 10 ns, 왕복); 버스 길이가 아니다 | `[fw]` |

**6/9 아이 다이어그램과 마스크** (`The eye diagram and its mask`)

| 화면 줄 (한글판) | 태그 |
|---|---|
| *그림이 무엇인가* | |
| 비트들을 한 비트 시간(UI)에 접어 그린다; 클럭은 recovered 또는 fixed (Setup > Clock) | `[fw]` |
| 차동 프로브(CH1 - CH2): 우성이 위쪽 레벨, 열성은 0 V 근처 | `[2016]` |
| *마스크는 표준인가?* | |
| ISO 11898-2:2016 본문에는 아이 마스크도 샘플 포인트도 없다(검색함) | `[2016]` |
| Keysight: ISO 11898-2는 CAN FD 마스크의 모양이나 경계를 정하지 않는다 (iCC 2020) | `[vendor]` |
| Keysight 마스크: 6점 다각형, 위·아래 경계는 수신 한계 0.5 / 0.9 V | `[vendor]` |
| 그러므로 마스크는 표준 템플릿이 아니라 계측기 관행이다 | `[vendor]` |
| 마스크 라벨의 `ISO`는 0.5 / 0.9 V의 출처를 뜻하며 규격 적합 주장이 아니다 | `[fw]` |
| 마스크 폭 +-0.15 UI, 모서리 0.05 UI, 샘플 포인트 중심: 우리가 정한 값, 출처 없음 | `[?]` |
| *마스크 모드 (Setup > Mask 줄)* | |
| ISO Fixed(기본): 고정 창 0.50 - 0.90 V, 아무것도 움직이지 못함; PASS / FAIL | `[fw]` |
| Auto-Track(REL): 창이 측정한 문턱을 따라감, 기본 0.40 - 1.00 V | `[fw]` |
| Auto-Track은 REF PASS / REF FAIL과 중립색 배지를 보이고 등급 색이 없다 | `[fw]` |
| 여유(margin): 샘플이 마스크에 닿기 전까지 마스크를 얼마나 키울 수 있나 (0 % = 가장자리) | `[fw]` |

**7/9 품질 창: 등급에 쓰는 지표** (`Quality overlay: graded metrics`)

| 화면 줄 (한글판) | 태그 |
|---|---|
| *등급 지표 네 개 (Quality 버튼); 배지는 그중 최악을 보인다* | |
| Mask margin: 모든 샘플이 안에 있는 가장 작은 마스크 배율; good >= +20 %, warn >= 0 % | `[fw]` |
| Eye width: 샘플 포인트에서 UI의 열린 부분; good >= 0.80 UI, warn >= 0.60 UI | `[fw]` |
| 눈 폭의 good 기준은 8 Mbit/s 이상에서 0.75 UI다 | `[fw]` |
| Eye height: 스윙 대비 비율; good >= 70 %, warn >= 50 % | `[fw]` |
| TIE pk-pk: 맞춘 클럭에 대한 에지 시각의 퍼짐, UI의 %; good <= 20 %, warn <= 35 % | `[fw]` |
| *등급을 만드는 법* | |
| 등급 = 네 개 중 최악; 결정한 지표에 > 표시 | `[fw]` |
| 시험한 파형이 100개 미만이면 잠정(Prov.); 10개 미만이면 COLLECTING | `[fw]` |
| 속도가 안 맞거나 데이터 구간이 없거나 샘플이 클리핑되면 N/A | `[fw]` |
| 직접 바꾼 기준은 (hand)로 표시; 히스테리시스가 배지 깜빡임을 막는다 | `[fw]` |
| *기준의 지위* | |
| 잘 동작하는 것으로 알려진 버스보다 약간 아래에 둔 권장값이며 표준의 값이 아니다 | `[?]` |
| 높이와 레벨은 Auto setup(또는 올바른 표시 범위)이 필요하다 | `[fw]` |
| Auto-Track에서 이 창은 참고값이다: REF, 등급 단어 없음 | `[fw]` |

**8/9 품질 창: 정보 전용** (`Quality overlay: information only`)

| 화면 줄 (한글판) | 태그 |
|---|---|
| *등급, 여유, 판정에는 절대 들어가지 않는다* | |
| 우성 1.5 .. 3.0 V: 라벨일 뿐이다 (Table 2의 정상 부하 출력) | `[fw]` |
| ACK edges left out: ACK 시작 에지는 데이터 격자를 벗어난다; 걸러서 세기만 하고 등급에 안 쓴다 | `[fw]` |
| 반사: 고립된 에지 뒤의 계단; 하늘색 = 계단, 회색 = 깨끗함 | `[fw]` |
| 거리 = 계단 폭 / (미터당 10 ns); 버스 길이가 아니다; 2 Mbit/s까지만 표시 | `[fw]` |
| Rec width: Figure 5의 tBit(Bus), (info) 표시; OK / OUT은 Table 13 / 14와 비교 | `[fw]` |
| 그 한계는 트랜시버 시험 회로의 값이다; 버스에서는 참고값이다 | `[fw]` |
| 설계상 등급에서 뺀 것: 비트율 편차, 오버슈트, 상승 시간, 배스터브, BER | `[fw]` |
| *품질 창의 다른 줄* | |
| Dom / Rec / swing: Auto setup과 레벨 감시가 잰 버스 레벨 | `[fw]` |
| Waveforms N, mask failed M: 접은 파형 중 마스크에 닿은 개수 | `[fw]` |

**9/9 출처와 읽지 않은 것** (`Sources and what was not read`)

| 화면 줄 (한글판) | 태그 |
|---|---|
| *1차 원문으로 읽은 것* | |
| ISO 11898-2:2016(E), 제2판 2016-12-15: Table 2, 3, 5, 6, 8, 9, 12-14, Figure 5 | `[2016]` |
| ISO/CD 11898-2, 1999년 9월 초안(대체됨): Table 4, 9, 10, 11 | `[1999]` |
| *2차: 다른 문서의 요약이지 표준이 아니다* | |
| 데이터시트: TI TCAN1044A-Q1과 TCAN1042-Q1, NXP TJA1044, Infineon TLE9350BXSJ | `[2nd]` |
| TI 노트 SLLA270과 SLOA101, Bosch CAN 2.0 (1991), Hartwich (Bosch) iCC 2013 | `[2nd]` |
| Hancock (Keysight) iCC 2020과 Keysight 노트 5991-0484 (고전 CAN 마스크) | `[vendor]` |
| *읽지 않은 것* | |
| ISO 11898-2:2024, ISO 11898-1, CiA 601-x, Keysight CAN FD 노트 5992-0437 | `[?]` |
| *이 글* | |
| 2026-12-20에 펌웨어 0.4.18용으로 정리; 출처가 다르면 ISO 11898-2:2016이 앞선다 | `[fw]` |

- **화면 그림(호스트 렌더, 패널 자체가 쓰는 같은 코드)**: `docs/plans/quality-shots/study_0.4.18_p1.png` ~ `p9.png`. 실제 패널이 아니다.
- **실기 확인 필요**: 패널에서의 Study 버튼 터치 위치, Prev / Next / Close 터치 반응, 글꼴 가독성과 줄 간격, 색(특히 `[2nd]` 회색과 `[fw]` 하늘색의 구별), 닫은 뒤 설정 화면 복귀. 호스트에서는 목록과 위치 계산, 끝에서 멈춤, 모든 줄의 폭만 확인했다. 한글 글리프는 펌웨어 글꼴에 없으므로 화면은 영어다.

#### 열성(recessive) 비트 폭 tBit(Bus): ISO 11898-2:2016 참고 지표 (펌웨어 0.4.17, 프로토콜 1.41)

- **무엇**: 차동 전압(VDiff)에서 열성 비트 하나의 폭. 하강 에지가 500 mV를 지나는 시점부터 다음 상승 에지가 900 mV를 지나는 시점까지(ISO 11898-2:2016 Figure 5). 기준: Table 13(1 초과~2 Mbit/s) 435~530 ns, Table 14(2 초과~5 Mbit/s) 155~210 ns. 1 Mbit/s 이하는 정의되지 않았고 8 Mbit/s는 이 표에 없다(그래서 "no ISO limit"과 공칭값 1/속도만 보인다).
- **등급과 무관(정보 전용)**: GOOD/WARN/BAD, 마진, 마스크, 판정, 기존 값 어느 것에도 들어가지 않는다. Quality 창에 회색 한 줄과 작은 OK / OK, some out / OUT 표시, 글자는 `(info)`.
- **주의(반드시)**: 이 한계값은 표준의 트랜시버 시험 회로(RL 60 옴, C2 100 pF, TXD 에지 10 ns 미만, 지배 5비트 + 열성 1비트) 기준이다. 실제 버스에서 잰 값은 참고일 뿐이며 범위 안/밖이 트랜시버 적합 여부를 뜻하지 않는다. 같은 문구가 MCP `note`와 `caveats`에 있다.
- **측정 방식**: 차동 프로브만(단일 채널은 n/a). 전압이 0.9 V 이상이었다가(무장) 500 mV 아래로 내려간 경우만 센다. 폭이 0.5 UI 이상 1.5 UI 미만인 단일 비트 펄스만 센다(0.4.19부터는 비트 복원이 정확히 1비트로 해석한 구간만 센다, 위 설치 점검 절)(2비트 이상 연속은 무시). 임계값은 절대값이라 마스크 모드, 레벨 감시, Auto setup이 움직이지 않는다. 레코드 앞 2샘플은 보지 않고, ACK 필터가 뺀 에지에 닿은 펄스는 뺀다. 리셋 이후 n / 최소 / 평균 / 최대를 누적하며 20개 이상일 때만 값을 보이고 그 전에는 `collecting`. 평균을 한계와 비교하고 `in_range`(최소 >= 하한, 최대 <= 상한)를 함께 알린다. 구간은 표시 속도가 2 또는 5 Mbit/s의 ±2 % 안일 때만 적용한다.
- **유효성 게이트**: 모든 캡처를 누적하고 게이트는 표시만 결정한다(CLIP 보류 때 캡처를 건너뛰는 방식은 2M에서 985개를 769개로 줄여 버렸다).
- **와이어/MCP**: EYE_GET_QUALITY 128 -> 160바이트(기존 오프셋 그대로, 128..159 추가). `scope_canfd_eye_result`의 `quality.recessive_width` = {state, reason, n, min_ns, mean_ns, max_ns, ui_ns, iso, note}. 1.41 미만 펌웨어는 `n/a`(요청을 거부하지 않는다). C와 Python은 비트 단위로 일치.
- **오프라인 값(152 cm 선, 속도별 120개 캡처)**: 2M n 985, 487.3 / 488.6 / 490.5 ns(표 13 안), 5M n 2575, 184.8 / 187.4 / 189.1 ns(표 14 안), 8M n 4084, 109.1 / 111.2 / 113.3 ns(한계 없음, 공칭 125 ns). 부동소수점 프로토타입과 0.3 ns 이내. 8M 6.30 m 선은 평균 183 ns로 단일 비트 창 상한(1.5 UI = 187.5 ns)에 가까워, 더 나쁜 선에서는 펄스가 통계에서 빠질 수 있다.
- **화면**: 패널 크기는 그대로(278 px), 줄 간격 32 -> 30 px로 줄여 한 줄을 넣었다. 호스트 렌더 그림: `docs/plans/quality-shots/recw_0.4.17_overlay_*.png`.
- **실기 확인 필요**: 패널에서의 글자 모양과 위치, 실제 버스의 값, 표시 OK/OUT. 실기 미확인, ISO 11898-2:2024판은 읽지 않았다. 근거 문서: `docs/plans/canfd-eye-render.md` 22장.

#### 마스크 모드: ISO Fixed(기본)와 Auto-Track(참고) (펌웨어 0.4.16, 프로토콜 1.40)

- **왜**: 0.4.7~0.4.15의 마스크는 측정한 문턱을 따라 움직여(Auto setup, 레벨 감시) 버스를 검사하지 않고 버스에 맞춰졌다. 0.8 V 중간 레일이 있는 버스도 마스크가 그 레일로 옮겨가 통과했다. 이제 기본 마스크는 아무것도 움직이지 못하는 절대 금지 구역이다.
- **ISO Fixed(기본, 부팅 때 항상)**: 차동 프로브 0.5~0.9 V(중심 700 mV, 반높이 200 mV; CH1 2850 / CH2 2150 mV, 반높이 100 mV), 가로 샘플 포인트 기준 ±0.15 UI, 모서리 0.05 UI. Auto setup·레벨 감시·속도·레벨 변경이 움직이지 않는다. 화면 `Mask 0.50-0.90V ISO`. `defaults`가 ISO로 되돌린다. SD에 저장하지 않는다.
- **Auto-Track(참고)**: 예전 동작. 측정한 문턱에 중심을 두고 반높이는 스윙의 15 %, Auto setup과 레벨 감시가 옮긴다. 화면 `Mask REL`, 판정 `REF PASS` / `REF FAIL`, 배지 `REF - Margin +N%`(등급 색 없음), MCP `quality.grade`는 `REF`.
- **전환**: MCP `scope_canfd_eye_config {"mask_mode": "iso_fixed" | "auto_track"}`, 설정 화면은 빈 줄이 없어 **Mask 행 순환**(Hexagon ISO, Rectangle ISO, Hexagon REL, Rectangle REL, Off)에 합쳤다. 전환하면 지도와 카운터를 지우고 마스크가 새 모드의 중심/반높이를 받는다. 손으로 바꾼 ISO 마스크는 `(hand)`로 표시된다.
- **참고 여유값(등급에 쓰지 않음)**: `quality.reference_values` = 가로 여유(UI), 세로 여유(mV), 샘플의 0.1 %가 걸리는 마스크 배율. 여유 %의 정의와 등급 기준은 그대로다. dominant 1.5~3.0 V 라벨은 정상 부하 출력 규격이며 표시만 한다.
- **반사**: 거리는 Rec>Dom 에지가 대표값이고 Dom>Rec는 보조(+30 % / +11 % 과대 추정, 대표 -1 % / -5 %). 표시 속도가 2 Mb/s를 넘으면 `n/a (2M only)`. 가정(v≈0.66c, 5 ns/m, 왕복 10 ns/m)은 `quality.reflection_info.assumptions`에 있다.
- **세로 눈금(표시만)**: 아이 화면 왼쪽에 차동 전압 눈금(0.5 V 또는 1 V 간격 등 범위에 맞춰 선택)과 `diff 0.5 V/div` 한 줄.
- **오프라인 검증(2026-12-20 캡처, ISO / Auto-Track)**: 짧은 1 m 2M +67 / +62 %, 5M +100 %+ / +85 %, 8M +100 %+ / +85 %(모두 PASS), 2M 한쪽 종단 +16 / +16 % WARN, **8M 6.30 m 긴 선은 ISO FAIL**(히트 54, 293개 중 44개 파형, -12 % BAD; Auto-Track은 REF FAIL 히트 32, 1개 파형, -9 %). 히트는 0.8 V 중간 레일(첫 반사 plateau)이 끝나며 샘플 포인트에서 0.5~0.6 V를 지나는 구간이다.
- **한계(문서에 명시)**: 가로 좌표(±0.15 UI, 모서리 0.05 UI)와 0.66c는 미검증, 마스크는 계측기 업체 관행(Hancock/Keysight, CiA iCC 2020 p.40)이지 표준 템플릿이 아니다. 0.5/0.9 V는 ISO 11898-2:2016 Table 8(제3자 사본으로 확인, 2024판 미확인). **실기 미확인**: 종단 제거 시 ISO FAIL/여유 변화, 8M 여유, 오버레이/배지 문구, Mask 행 순환 UI, 눈금 가독성. 자세한 내용은 `docs/plans/canfd-eye-render.md` 21절.

#### 레코드 시작 가드 (펌웨어 0.4.15, 프로토콜 1.39 불변)

- **문제**: 0.4.14의 ACK 필터를 켜도 실제 2 Mb/s 버스에서 0.85 UI(-0.15 UI)의 기둥, 마스크 히트(499개 중 4개), 등급 BAD, TIE pk-pk 88 ns가 남았다. 이상치는 마지막(ACK) 에지가 아니라 **런의 첫 에지**였다(레코드 샘플 1, 잔차 -73 ~ -79 ns, 120개 중 4개).
- **원인**: 풀 길이 레코드(16382샘플)는 링 8192워드 중 8191워드다. 레코드의 첫 워드(샘플 0, 1)는 레코드 끝 두 워드 뒤의 신호다. FPGA 쓰기가 마지막 필요한 워드 뒤에도 몇 워드 더 가서 가장 오래된 워드를 덮어쓴다(testbench의 정지 지연 0~3워드와 일치). 근거: 샘플 1 -> 2에서만 1 V 넘는 점프(120개 중 64, 2M 40개 중 21, 8M 300개 중 148), 샘플 0이 레코드 마지막 샘플과 0.3 V 이내인 레코드가 2 Mb/s 160개 중 160개, 8M은 에지로 끝나는 98개 중 89개가 그 에지를 이어 간다. **읽기 경로 문제가 아니다**(더미 스트로브 있음, READ_RAW와 UI가 같은 워드를 읽는다). 실기 측정은 아니다(추정).
- **가드**: 엔진이 레코드의 앞 2샘플(`EYE_REC_GUARD`, 한 워드)을 에지 검출, 레벨 측정(Auto setup, 레벨 감시), 에지 프로파일, 클립 표시, 폴딩, TIE, 마스크 판정에서 뺀다. 시간축은 레코드 기준 그대로다. 항상 켜짐, 와이어·저장 변경 없음(SD 709 불변).
- **효과(실제 120개, 필터 켬)**: TIE pk-pk 88.6 -> 9.7 ns, 최대 잔차 79 -> 4.9 ns, 에지 4개 제외, 마진 +61 % GOOD 유지(필터 끔: +19 % WARN: ACK 에지도 실재). 2M 종단 1개와 8M은 사실상 불변(8M 에지 2개).
- **정정**: 0.4.14에서 기둥을 ACK 에지만의 탓으로 본 것은 불완전했다(원인 둘). 0.4.14 보고의 "8M의 유일한 off-grid 에지 +12.9 ns"는 ACK 에지이지 이 현상이 아니고, "8M 1/646 단발 마스크 히트"는 가진 300개에서 재현되지 않는다. 마스크 히트(4/499)도 오프라인 120개에서는 재현되지 않았다(어느 조합이든 0).
- **한계**: 같은 앞 2샘플이 풀 길이 캡처 전체(MCP `scope_capture` 포함)에 있고 가드는 눈에만 있다. 근본 수정은 풀 길이를 8190워드(16380샘플) 이하로 제한하는 것이나 와이어 한계 변경과 실기가 필요해 하지 않았다.
- **같이 바뀐 것(표시만)**: Quality 상세 창이 뒤의 지도를 4분의 1이 아니라 16분의 1로 어둡게 해 글자와 겹쳐 보이지 않는다. 전후 그림은 `docs/plans/quality-shots/overlay_0.4.14_*.png`, `overlay_0.4.15_*.png`.
- **실기 확인 필요**: 같은 2 Mb/s 버스에서 기둥과 FAIL이 사라지는지, TIE pk-pk(약 10~20 ns 기대, 약속 아님), GOOD 복귀, 상세 창의 글자 가독성과 지도 비침. 근거 문서: `docs/plans/canfd-eye-render.md` 20장.

#### ACK 에지 필터와 유효성 게이트 (펌웨어 0.4.14, 프로토콜 1.39)

- **문제**: 실제 2 Mb/s 버스에서 눈의 0.85 UI(-0.15 UI) 자리에 0 V부터 문턱 바로 아래까지 "기둥"이 보였다(마스크 히트 77/14,830, 4/499 파형, 마진 -10 %, BAD, TIE pk-pk 92 ns = 0.18 UI인데 rms는 4.5 ns). 가설은 데이터 구간의 마지막 에지가 ACK 시작 에지라는 것이다. ACK는 수신 노드가 자기 샘플 포인트와 루프 지연에 맞춰 구동하므로 데이터 격자에서 벗어나 있지만 T/5 허용 안에는 들어와, 그 에지의 문턱 아래 부분이 맵·마스크 판정·TIE에 들어갔다.
- **가설 검증(실제 캡처로, 솔직하게)**: 구조는 확인됐다. 프레임 끝이 있는 레코드에서 데이터 구간의 마지막 에지는 ACK 시작 에지(recessive→dominant)이고 그 뒤에 정확히 1 비트 길이의 dominant가 온다. 그러나 **기둥 자체는 가진 캡처에 없었다.** 2 Mb/s 종단 1개 버스는 ACK가 데이터 격자 위(0 UI)에 있어 히트가 필터 켬/끔 모두 0이고, 8 Mb/s에서 격자를 벗어난 ACK 에지는 하나(+12.9 ns, 0.10 UI)이며 이것이 TIE 최대 이상치다. 사용자의 실패 버스(-0.15 UI)는 캡처되지 않았다. 시뮬레이터에서 ACK를 격자 밖으로 두면 증상이 거의 그대로 재현되고(`data_2M_late_ack`: 필터 끔 22 히트·BAD·TIE 95 ns, 켬 0 히트·GOOD·24 ns) 필터가 없앤다. 이것은 메커니즘의 증거이지 그 버스에 대한 증명이 아니다.
- **필터**: (a) 기록에서 마지막 에지 뒤에 무언가 더 있으면(프레임의 ACK 시작 에지) 그 에지를 잔차와 무관하게 뺀다. (b) 그 에지가 레코드의 마지막이면, 앞 에지들로 맞춘 클록에서의 잔차가 T/10을 넘을 때 뺀다. (a)만으로는 레코드가 ACK 직후에 끝나는 경우를 못 보고, (b)만으로는 8M 이상치(12.9 ns, 한계 12.5 ns)를 놓쳐서 둘을 합쳤다. 극성은 따지지 않는다(프로브 반전 대비). 데이터 구간에만 적용하고 공칭 구간과 Classic CAN에는 적용하지 않는다. 뺀 에지는 클록 맞춤·TIE·에지 수·맵·마스크 판정에서 모두 빠진다. 그 구간의 샘플은 따로 마스크 검사만 해서 `ack_hits`로 센다. `ack_edges`와 `ack_hits`는 `mask_hits`, 실패 파형, 판정, 등급에 들어가지 않는다.
- **실제 캡처 제외 비율**: 2 Mb/s 종단 1개 1,410개 중 9개(0.64 %), 8 Mb/s 긴 선 48,372개 중 4개(0.008 %). 레코드(약 82 µs)에 프레임 끝이 있을 확률이 2 Mb/s에서 약 23 %, 8 Mb/s에서 약 0.7 %라서 차이가 난다.

| 데이터 | 필터 | 마스크 히트 | TIE pk-pk | 마진 | 등급 |
|---|---|---|---|---|---|
| 2 Mb/s 종단 1개, 캡처 40개 | 끔 / 켬 | 0 / 0 | 72.4 / 72.5 ns | +16 % / +16 % | WARN / WARN |
| 8 Mb/s 긴 선, 캡처 300개 | 끔 / 켬 | 0 / 0 | 16.4 / 10.0 ns | +20 % / +20 % | GOOD / GOOD |
| 시뮬레이터 `data_2M_late_ack`, 60개 | 끔 / 켬 | 22 / 0 | 95 / 24 ns | -35 % / +56 % | BAD / GOOD |

실제 데이터에서는 8M의 TIE 이상치 하나만 달라지고 판정은 같다. 2 Mb/s 종단 1개의 TIE 72 ns는 ACK 때문이 아니다.

- **유효성 게이트**: 측정이 믿을 만하지 않으면 배지가 등급 대신 회색 중립 문구를 보인다. `COLLECTING 4/10`(파형 10개 미만), `COLLECTING - Auto setup`(Auto가 레벨 측정 중), `COLLECTING - re-measured`(레벨·속도를 방금 다시 잼, 쿨다운), `N/A - rate mismatch`(속도 불일치: Auto 속도 단계 실패 또는 속도 맞춤 경고 3회 연속), `N/A - no data phase`(데이터 구간 없음), `N/A - clipped`(클리핑, 5 캡처 유지). "Prov."(100개 미만 잠정)와는 별개이며, 게이트가 닫혀 있으면 MCP `quality.grade`는 `null`이고 `quality.gate`가 이유를 말한다. 값(마진·폭 등)은 계속 나온다.
- **MCP**: `scope_canfd_eye_result`의 `excluded`(`ack_filter`, `ack_edges`, `ack_hits`, `edges_kept`, `edges_excluded_pct`), `scope_canfd_eye_config`의 `ack_filter`(기본 켬, 바꾸면 맵·카운터 초기화, 저장 안 함, SD 709 불변). 펌웨어 0.4.14 미만은 `excluded`가 없고 `ack_filter`를 거부한다. 스코프 상세 창에는 "ACK edges left out: N edges, M hits (not graded)" 줄이 추가된다.
- **한계(솔직하게)**: 실패 버스의 기둥이 사라지는지는 아직 확인하지 못했다. 필터는 꼬리가 있는 마지막 정상 데이터 에지도 함께 빼며(2 Mb/s 9개 중 6개, 8 Mb/s 4개 중 2개), 통계에는 영향이 거의 없지만 0은 아니다. 격자에 일치하는 ACK 에지도 같이 빠진다(무해). T/10 한계와 게이트 수치(10개, 3회, 5회)는 설계값이다. Classic 골든 해시 0x3B7C80A1은 고정 맵의 렌더 해시라 변하지 않지만, 접힘 결과는 빠진 구간만큼 달라진다.
- **실기 확인 필요**: 같은 2 Mb/s 버스에서 기둥과 FAIL이 사라지는지, TIE pk-pk 값, GOOD이 돌아오는지, `ACK edges left out` 줄이 올라가는지, 필터 끔(MCP)으로 기둥이 다시 나오는지, 처음 10개 동안 `COLLECTING n/10`, Auto 재측정 후 쿨다운 표시, 속도를 틀리게 했을 때 `N/A - rate mismatch`, 클리핑 때 `N/A - clipped`. 가능하면 그 버스의 프레임 끝이 들어간 2 Mb/s 캡처를 새로 받아 달라.

#### 실행 중 버스 레벨 변화 재측정 (펌웨어 0.4.12)

실기(2026-12-20, RPi 2 Mb/s): 종단 한쪽을 끄면 dominant 차동 레벨이 2.38 V에서 2.97 V로 올라간다. 처음 관찰(2.97 V 레일이 범위 위쪽에 붙음)은 알고리즘 결함이 아니라, Auto가 레벨을 start 때 한 번만 재는데 그 뒤에 종단을 껐기 때문이었다(종단 2개로 다시 start하면 문턱 1.20 V, range -1100..3500으로 2.38 V 버스에 정확히 맞는다). 프로토콜은 그대로(1.37).

- **추정은 정상**: 종단 1개 상태의 실제 캡처 40개로 확인했다. 캡처 1개만으로도 recessive 62~67 mV, dominant 2974~2981 mV로 정확히 나온다(문턱 1520 mV, range -1400..4500, 트리거 코드 225; C와 Python 일치). 중간 계단(0.78 V, 1.97 V, 각 2 % 정도)에 속지 않는다. 8M 실캡처 300개와 합쳐 340개에서 오탐은 0이었다.
- **레벨 감시**: 레벨을 잰 뒤에도 캡처 2번에 1번씩 같은 히스토그램 추정을 다시 한다. 현재 설정이 가진 레벨(문턱 ± 5 × 히스테리시스)과 **진폭의 15 %**(최소 100 mV) 넘게 다른 값이 **3번 연속**(서로도 그 범위 안) 나오면 시작할 때처럼 다시 맞춘다: 문턱, 히스테리시스, 밴드, 트리거 레벨, (직접 정한 게 아니면) 마스크와 range. 지도·카운터는 새로 시작하고 8캡처 쉰다. 한두 창짜리 튐은 무시한다.
- **직접 정한 것은 존중**: 레벨을 직접 정하면(LEVELS 상태가 사라짐) 감시가 꺼지고, 마스크·range를 직접 정했으면 그대로 두며(마스크는 맞지 않으면 경고만), Auto setup을 끄면 감시하지 않는다.
- **화면 한 줄**: `Auto setup: Th 1.52 V, hyst 0.29 V, re-measured levels, data 2M (auto), mask auto`(88자 이내, trigger/phase 문구가 양보하고 마스크 경고와 겹치면 data 문구도 뺀다).
- **한계**: 두 노드의 레벨이 번갈아 나오는 버스는 창끼리 일치하지 않아 처음 값을 유지한다. 15 % 미만 변화는 따라가지 않는다. ADC가 잘리는 레일은 잘린 값을 따른다.
- **실기 확인 필요**: 종단 2개로 시작해 실행 중에 하나를 끄면 몇 초 안에 노트가 `re-measured levels`로 바뀌고 문턱 약 1.5 V, range 약 -1.4~4.5 V로 지도가 새로 시작되는지, 다시 켜면 반대로 돌아오는지.

#### 표시 범위: Auto가 레벨에 맞추고, 직접 정한 범위는 유지 (펌웨어 0.4.11)

실기 관찰(RPi 2 Mb/s, 종단 한쪽 제거): dominant 차동 레벨이 2.97 V까지 올라 기본 범위(-1000..3000 mV) 맨 위에 레일이 붙어 화면 맨 위 줄(Auto 노트/통계)과 겹쳐 보였다. 프로토콜은 그대로(1.37).

- **원래 동작**: Auto는 0.4.5부터 레벨을 잴 때 표시 범위도 "각 레벨 바깥으로 진폭의 절반(100 mV 단위로 올림)"으로 맞춘다. 이 버스(0.13 / 2.97 V)라면 -1300..4400 mV라서 dominant 레일은 화면 위에서 4분의 1 아래에 온다(시뮬레이터 2.3 / 2.97 / 4.0 V 버스 테스트로 확인). 따라서 레일이 맨 위에 붙어 있었다면 그 실행에서 레벨 측정이 안 된 경우(Auto 끔, no signal, 측정 중 취소)이거나 레벨 측정 뒤에 범위를 밖에서 덮어쓴 경우다. `auto_status`와 `range_set_by`를 먼저 확인할 것.
- **직접 정한 범위는 유지**: MCP `range_mv`로 기본값이 아닌 범위를 넣으면 "직접 정함"(CFG flags 비트 4, 읽기 전용, MCP 설정의 `range_set_by`)이 되어 다음 시작에서도 Auto가 범위를 건드리지 않는다. 문턱·히스테리시스·밴드·마스크·트리거는 그대로 레벨에서 자동으로 맞춘다. 기본값으로 되돌리거나(터치 Probe 단계 포함) Eye defaults를 누르면 다시 Auto 몫이다. 범위는 저장되지 않으므로 부팅 뒤에는 Auto 범위로 시작한다. 측정 중에 범위를 직접 바꾸면 예전처럼 측정이 취소된다.
- **최소 여백 300 mV**: 각 레벨 바깥 여백 = 진폭의 절반과 300 mV 중 큰 값(진폭 200 mV 버스는 예전 100 mV 여백).
- **화면 한 줄**: `... mask auto, range auto`. 한 줄(88자)에 자리가 없으면 `trigger set`이 먼저 빠지고, 그래도 안 들어가면(속도 실패 줄 등) `range auto`를 생략한다. 직접 정한 범위는 표시하지 않는다.
- **상호작용**: 범위는 문턱·밴드·마스크 계산에 들어가지 않는다(두 레벨만의 함수). 범위는 레벨을 찾는 그 캡처에서만 바뀌고 그때 지도·카운터도 새로 시작한다.
- **한계**: 측정된 극값(오버슈트 한 번)으로 범위를 넓히지는 않는다. 스코프 V/div 때문에 ADC가 잘리는 레일은 낮게 읽히고 범위도 그 값을 따른다.
- **실기 확인 필요**: 종단 한쪽 제거 버스에서 시작 후 노트 끝이 `range auto`이고 dominant 레일이 화면 안쪽에 있으며 PASS인지, `range_mv`를 직접 넣고 끝냈다가 다시 시작해도 범위가 유지되고 문턱은 버스를 따르는지.

#### Glow 커널 b → k (펌웨어 0.4.10)

Tommy 결정(2026-12-20). 실제 8 Mb/s 긴 선 캡처 300개로 비교한 결과(`docs/plans/glow-ab/`)에 따라 Graded의 Glow 커널을 바꾼다. 프로토콜은 그대로(1.37). 표시 전용이다: 지도·카운터·판정은 원샘플 그대로이고, Dots·Lines·Classic 경로도 그대로다.

- **설치 커널 b(0.4.9까지)**: 가로 [1 2 1] × 세로 [1 2 1] / 16, 올림. 측정 셀 옆은 모두 켜진다.
- **새 커널 k(0.4.10)**: 가로 [1 6 1]/8 × 세로 [1 2 1]/4(합 32), **반올림**, 측정된 셀은 **최소 1**. 이웃 셀은 주변 가중이 충분할 때만 켜진다(샘플 하나일 때 위·아래 셀은 히트 3 이상, 좌·우 셀은 8 이상, 대각선은 16 이상).
- **근거**(Dots 대비, 8M 긴 선): 눈 개구부 높이 -5 % → **-2 %**, 폭 -10 % → **-5 %**. 레일 줄무늬(ADC 코드 36 mV 대 맵 한 칸 23 mV)는 b와 같이 가려진다(peak/valley 1.3). 가로 번짐 σ 0.71 → 0.50칸이라 에지가 또렷하다. 칠한 면적 +87 % → +69 %.
- **비용**: 셀당 shift-add 2개와 select 1개 추가, 곱셈기·행 버퍼 추가 없음(프레임당 약 3 ms → 3.7 ms, 스케일 추정이며 실측 아님).
- **달라 보이는 점**: 샘플이 드문 초기 화면은 예전보다 흐리다(외톨이 샘플은 자기 셀만 1단계). Dots의 흰 코어는 b와 마찬가지로 없다.
- **실기 확인 필요**: 8M 눈이 수백 캡처 뒤 레일이 이어지고 줄무늬가 없으며 개구부가 예전 이상으로 넓은지, 처음 몇 캡처가 읽을 만한지.

#### 설정 저장 (펌웨어 0.4.8)

CAN FD Eye의 핵심 설정이 전원을 껐다 켜도 남는다. 스코프가 전원 끌 때 설정을 SD 카드(섹터 709)에 저장하는데, 거기서 아무도 쓰지 않던 빈 워드 3개(204~206)에 Eye 설정을 함께 넣고 부팅 때 읽어 온다. 프로토콜은 그대로다(펌웨어 0.4.8, 프로토콜 1.37).

- **저장되는 것**: Nominal / Data rate(125k·250k·500k·1M·2M / 없음·1·2·3·4·5·6·8·10M), Probe, Clock, Phase shown, 표시 설정(Display 팔레트·강도·Glow·Guides·Trace·Classic), Auto setup 끔, Stop on fail, Persistence, 직접 정한 샘플 포인트(25 퍼밀 단위), "데이터 속도를 직접 정했는가".
- **저장 안 되는 것**: 임계값·히스테리시스·밴드·표시 범위·마스크 중심/높이(Auto가 시작할 때마다 새로 재므로. Auto를 끄면 프로브 기본값으로 돌아온다), 마스크 모양·폭·모서리·마진, 리밋, 판정 기준, 실패 한도, 시험 길이, 샘플 포인트 허용 비율. 이것들은 기본값이거나 속도의 프리셋으로 시작한다. 마스크를 직접 바꿨다는 표시(`(hand)`)도 값을 저장하지 않으므로 같이 사라진다. 이유: 워드 3개(48비트)에 64바이트 설정이 다 들어가지 않아, 사용자가 화면에서 고르는 값과 재시작이 조용히 지워 버릴 "직접 정한" 값을 우선했다.
- **데이터 속도**: Auto가 맞춘 속도(8M 등)는 부팅 뒤에도 "Auto가 쓴 값"으로 복원되어 다음 시작에서 Auto가 버스를 다시 재고 따라간다. 설정 화면이나 MCP(`data_bps`)로 직접 정한 속도만 "직접 정함"으로 남는다(Eye defaults로 해제).
- **샘플 포인트**: 프리셋과 다른 값만 "직접 정함"으로 저장하고, 같은 값은 속도의 프리셋을 계속 따라간다. 25 퍼밀 단위로 저장되므로(화면이 만드는 값은 모두 25 단위) MCP로 넣은 712는 700으로 돌아온다.
- **표에 없는 속도**(MCP로만 넣을 수 있는 83.3k, 3.3M 등)는 저장하지 않고 두 속도 모두 기본값(500k / 2M)으로 돌아온다.
- **안전장치**: 새 워드는 설정 레코드 검사(`srec_check`)에 넣지 않았다. 워드나 마커가 잘못되어도 레코드 전체가 거부되어 모든 설정이 초기화되는 일은 없고, 그 항목만 기본값이 된다(워드마다 마커 0xE / 0xD / 0xC, 값마다 범위 검사). 체크섬, 수명 기록(224~255)과 다른 워드는 예전과 똑같이 쓰인다. 예전 펌웨어는 이 워드를 읽지도 지우지도 않는다(0.4.7 카드에 0.4.8을 올리면 저장된 값이 없어 기본값으로 시작하고, 첫 전원 끄기 때 기록된다).
- **저장 시점**: 전원 끌 때(와 `scope_reboot`의 설정 저장)뿐이다. 전원이 갑자기 끊기거나 멈추면 그 세션의 변경은 사라진다. 스코프 설정의 "Restore default settings"는 Eye 설정도 기본값으로 되돌린다.
- **실기 확인 필요**: 8M을 직접 고르고 샘플 포인트를 바꾼 뒤 전원 껐다 켜기(그대로 남고 `(hand)` 표시), 직접 안 정하고 Auto가 5M을 찾은 뒤 껐다 켜기(다음 시작에서 Auto가 다시 추정).

#### Auto setup (자동 설정)

꺼진 상태에서 아이를 **시작**하면(MCP `start`, 터치 CTRL > Display > CAN FD eye 모두) 스코프가 알아서 맞춘다. 일시정지 후 다시 시작(resume)할 때는 하지 않는다.

1. 수집 설정: 필터 끔, 기록 16,382 샘플(트리거 앞은 nominal 속도에 따라 정해짐: 500 kb/s에서 3,216, 펌웨어 0.4.9부터), 트리거 **Auto** 모드(신호가 없어도 화면이 계속 갱신됨), 트리거 채널은 프로브 채널(차동·CH1은 CH1 상승, CH2는 CH2 하강 = 우성으로 바뀌는 에지), 500 ns/div(200 MS/s), RUN.
2. 그다음 들어오는 파형에서 열성(recessive)·우성(dominant) 두 레벨을 잰다. 임계값 = 두 레벨의 가운데(진폭 50 %), 히스테리시스와 밴드 = 진폭의 10 %, 표시 범위 = 레벨 바깥으로 진폭 절반, 트리거 레벨 = 트리거 채널 두 레벨의 가운데. 레벨을 찾은 순간 지도와 카운터를 새로 시작한다.
3. **데이터 속도**(펌웨어 0.4.6부터): 레벨을 찾은 뒤 다음 캡처들의 데이터 구간 에지 간격으로 버스의 데이터 속도를 재서 1·2·4·5·8 Mbit/s 중 가장 가까운 값(오차 5 % 이내)에 맞춘다. 설정된 `data_bps`와 다르면 바꾸고 지도·카운터를 새로 시작한다(nominal 속도는 건드리지 않는다). 간격이 최소 64개 모여야 판단하며 보통 1~5번 캡처면 된다. 스코프를 껐다 켜면 마지막 속도로 시작하지만(펌웨어 0.4.8부터 설정이 저장된다), Auto가 맞춘 속도는 "Auto가 쓴 값"이라서 시작할 때 버스에서 다시 측정해 따라간다(예: 8M 세션 뒤 5M 버스).
   - **직접 정한 데이터 속도는 존중한다**: 기본값에서 `data_bps`를 직접 바꾼 적이 있으면(MCP, 설정 화면 프리셋) 자동 설정은 값을 바꾸지 않고 확인만 한다. 버스와 다르면 주황 경고 `bus rate differs, kept`. 기본값(Eye defaults)을 누르면 다시 자동으로 따라간다. 레벨 측정 중에 속도를 직접 바꾸면 속도 측정이 멈춘다(`data rate set by hand`).
   - 표준 속도가 아니거나(예: 3·10 Mbit/s, 오차 5 % 초과) 데이터 구간 에지가 너무 적으면(classic CAN만 흐르거나 트래픽이 드문 버스, 128번 캡처) 포기하고 속도를 그대로 둔다(상태 비트 0x80, `data rate unusual` / `no data phase seen`).
4. 마스크는 바꾸지 않는다(사용자가 정한 금지 영역). 레벨에 맞지 않으면 경고만 한다.

아이 화면 카운터 아래에 한 줄로 결과가 나온다.

| 화면 문구 | 뜻 |
|---|---|
| `Auto setup: 200 MS/s, 16k record, Auto trigger; measuring bus levels...` (회색) | 수집 설정 끝, 레벨 측정 중 |
| `Auto setup: Th 1.05 V, hyst 0.21 V, trigger set` (회색) | 레벨로 임계값·히스테리시스·트리거 레벨을 맞춤 |
| `...; mask does not fit the levels` (주황) | 마스크가 레벨에 걸림: 마스크 중심·높이를 직접 조정 |
| `Auto setup: no signal yet: two bus levels not found` (주황) | 8번 잡아도 두 레벨이 안 보임(트래픽·프로브·V/div 확인). 64번까지 계속 찾음 |
| `Auto setup: no signal found; levels left as set` (주황) | 64번 동안 못 찾아 포기, 레벨은 그대로 |
| `Auto setup: levels set by hand` (회색) | 측정 중 임계값·범위·프로브·기본값을 직접 바꿔서 멈춤 |
| `Auto setup: Th 1.05 V, hyst 0.21 V, trigger set, measuring rate...` (회색) | 레벨은 맞췄고 데이터 속도를 재는 중 |
| `...trigger set, data 8M (auto)` (회색) | 버스에서 읽은 데이터 속도로 바꿈(또는 `(checked)`: 직접 정한 값이 버스와 같음) |
| `...; bus rate differs, kept 2M` (주황) | 직접 정한 데이터 속도가 버스와 달라 그대로 둠: 버스를 확인하거나 기본값으로 되돌리기 |
| `...; data rate unusual, kept 2M` / `no data phase seen, kept 2M` (주황) | 표준 속도가 아니거나 데이터 구간 에지가 없어 읽지 못함 |
| `...trigger set, data rate set by hand` (회색) | 속도 측정 중 데이터 속도를 직접 바꿔서 멈춤 |

끄기: 설정 화면 **Auto setup** 줄을 눌러 `On (at start)` / `Off`, 또는

```json
scope_canfd_eye_config {"auto_setup": false}
```

MCP `scope_canfd_eye_control {"action": "start"}` 응답의 `auto_setup.changed`에 바뀐 설정이 `[전, 후]`로 나온다(예: `"total_samples": [4000, 16382]`).
결과(`scope_canfd_eye_result`)의 `config.auto_status`에 지금 상태가 있다. 데이터 속도는 `config.data_rate` `{bps, state}`(state: `measuring` / `ok` / `set_by_hand` / `failed`)로 나오고, 읽지 못했거나 직접 정한 값이 버스와 다르면 caveats에 이유가 붙는다. `scope_canfd_eye_config`로 `data_bps`를 직접 바꾸면 "자동 설정은 이 값을 확인만 한다"는 안내가 붙는다(펌웨어 0.4.6 이상). 실제 CAN 버스에서는 아직 시험하지 않았다(6장).

아이 화면이 RUN 중일 때 `scope_capture`를 하면, 끝난 뒤 스코프를 다시 RUN으로 돌려놓는다(아이는 RUN일 때만 쌓이기 때문). 응답 caveat에 그렇게 적힌다.

자주 쓰는 설정 인자(전체는 도구 정의 참고):

- `mask`: `"off"`, `"rect"`, `"hexagon"`. `mask_margin_pct`: -50 ~ 100.
- `clock`: `"recovered"`(송신기 클럭을 따라감) / `"fixed"`(설정한 속도 고정, 속도 오차가 눈이 흐르는 모습으로 보임).
- `persistence`: `"infinite"`, `"1s"`, `"5s"`, `"20s"`.
- `criterion`: `"hits"` / `"waveforms"`, `fail_limit`, `stop_on_fail`, `test_waveforms`.
- `sample_point_pct`: 10 ~ 95.

보게 될 것:

- `start`하면 스코프 화면이 아이 화면으로 바뀐다. Spectrum·Frequency response 화면은 닫히고 roll은 꺼진다.
- 화면에 밀도 지도, 마스크, 카운터(검사한 파형 수, 실패 수, 비트 수, hit, PASS/FAIL)가 실시간으로 바뀐다.
  벤치에서 카운터가 81 -> 208 파형으로 늘어나는 것을 확인했다(1 kHz 사각파 입력).
- `scope_canfd_eye_image`는 PNG 그림과 숫자 결과를 함께 돌려준다. USB로 약 146 KB.
- 설정 응답에는 항상 "defaults ... source is unverified (no ISO 11898 text checked)" caveat가 붙는다.
- 속도·위상·프로브·클럭·레벨·범위를 바꾸면 지도와 카운터가 지워진다(`MAP_CLEARED`).
  샘플 포인트·마스크·리밋·판정 기준은 카운터만 지운다(`COUNTS_CLEARED`).

#### 터치로 쓰기 (브랜치 `canfd-ui`)

켜기: Scope 화면에서 오른쪽 막대 **CTRL** -> **Display** -> 세 번째 줄 **CAN FD eye**.
(Spectrum 화면에서는 먼저 메뉴 -> Scope로 간다. 아이는 Scope의 Display 변형이다.)
켜면 MCP의 `start`와 똑같이 Spectrum·Frequency response 화면이 닫히고 roll이 꺼진다. X-Y와 Phosphor 스위치는 그대로 두었다가 나올 때 돌아온다.

![CTRL > Display: Normal, X-Y, CAN FD eye](screenshot:canfd-eye-display)

아이 화면 오른쪽 아래 버튼 네 개:

![CAN FD eye 화면과 버튼 줄](screenshot:canfd-eye)

| 버튼 | 하는 일 | MCP의 같은 동작 |
|---|---|---|
| Pause / Resume | 쌓기 멈춤 / 다시 쌓기(카운터 유지). 시험 길이를 다 채우면 Done(회색, 눌러도 아무 일 없음) | `pause` / `resume` |
| Reset | 지도와 카운터 지우기 (Done이면 다시 쌓기 시작) | `reset` |
| Setup | 설정 화면 열기 | `scope_canfd_eye_config` |
| Exit | Scope 화면으로 (데이터는 남는다. 다시 시작하면 새 시험이라 지도·카운터가 지워진다, 펌웨어 0.4.6부터) | `exit` |

그래프의 다른 곳을 누르면 아무 일도 없다(Scope의 탭 줌·드래그는 아이 화면에서 꺼진다). 시간축·V/div는 위쪽 ACQ·채널 메뉴로 바꾼다.
CTRL 페이지 두 번째 칸도 아이 화면에서는 **Eye setup**(값 줄: 보고 있는 구간의 속도, 예 `500k`)이 되어 같은 설정 화면을 연다.
Display -> Normal 또는 X-Y를 고르면 아이에서 나온다. 메뉴의 모드 줄(Scope, Spectrum, Frequency response)과 roll도 아이를 끝낸다.

설정 화면(Settings 화면과 같은 모양, 오른쪽 위 Back):

![CAN FD eye setup](screenshot:canfd-eye-setup)

| 줄 | 터치 | 값 |
|---|---|---|
| Nominal rate | - / + | 125k, 250k, 500k, 1M (MCP가 다른 값을 넣었으면 가까운 단계로 이동). 값이 바뀌면 프리셋 미리보기 창 |
| Data rate | - / + | Off (CAN), 1M, 2M, 4M, 5M, 8M. nominal보다 낮은 값은 건너뜀. 프리셋 미리보기 창 |
| Phase shown | 누르기 | Nominal / Data. 데이터 구간이 없으면 회색 |
| Probe | 누르기 | CH1 - CH2 -> CH1 (CANH) -> CH2 (CANL). 레벨·표시 범위·마스크 중심/높이가 그 프로브의 기본값으로 바뀜 |
| Clock | 누르기 | Recovered / Fixed |
| Threshold | - / + | 50 mV 단위, 표시 범위 안 |
| Sample point | - / + | 보고 있는 구간의 값, 2.5 % 단위, 10 ~ 95 %. 속도의 프리셋과 다르면 값 뒤에 `(hand)` |
| Mask | 누르기 | Off -> Rectangle -> Hexagon. 마스크 폭·모서리가 속도의 프리셋과 다르면 `(hand)` |
| Mask margin | - / + | 10 % 단위, -50 ~ +100 %. 마스크가 Off면 회색 |
| Display | 누르기 | Graded heat -> Graded green -> Graded teal -> Classic (브랜치 canfd-render). 결과·카운터는 같다 |
| Guides | 누르기 | On / Off (기본값 Off, Eye defaults도 Off로 되돌림): Graded의 판정 기준선(Dom / Th / Rec, 마스크 범위, SP). Classic에서는 회색(자기 선을 그림) |
| Trace | 누르기 | Dots -> Glow (기본) -> Lines. Glow는 측정 샘플마다 주변 3x3에 부드러운 번짐을 칠한다(표시 전용, 샘플 사이는 그리지 않음. 펌웨어 0.4.10부터 가로 [1 6 1]/8 × 세로 [1 2 1]/4, 반올림, 측정 셀 최소 1). Dots는 측정 셀만. Lines는 연속 샘플 사이를 그린 선으로 잇는다(측정값 아님, 판정에는 안 들어감). Lines로/에서 바꾸면 지도만 지운다. Classic에서는 회색 |
| Auto setup | 누르기 | (오른쪽 아래, Eye defaults 옆) On (at start) (기본) / Off. 시작할 때 자동 설정을 할지. 바꿔도 지도·카운터는 안 지워짐 |

**Study** 버튼(Eye defaults 오른쪽)은 CAN / CAN FD 물리계층 안내 9페이지를 연다(펌웨어 0.4.18, 아래 "Study 페이지" 절). 아래 **Eye defaults**는 확인 창을 거쳐 지금 프로브 모드의 기본값으로 되돌린다. 고른 속도는 유지하고 속도에 따라 정해지는 값은 그 속도의 프리셋으로 간다(MCP `defaults: true`와 같음, "속도 프리셋" 참고).
마스크가 비트 밖으로 나가는 값(예: 샘플 포인트 87.5 %에 육각형 마스크)은 적용하지 않고 주황색 한 줄로 이유를 보여 준다. MCP에서 같은 값을 보내면 같은 이유로 `E_BAD_ARG`(detail 38)가 난다.
**Graded**(기본): 측정 샘플만 쓰고(Classic과 같은 지도) 각 샘플 주변을 부드럽게 번지게(Glow) 칠하며, 히트 수를 로그 눈금 32단계 색으로 칠한다(1~2회 히트는 아주 흐리게, 많이 겹친 곳은 밝게). 그리드와 판정 기준선(Dom / Th / Rec 레벨, 마스크 범위, SP 선, 쓸 수 있는 SP 구간)은 점선으로 파형 아래에 깔리고, 라벨은 오른쪽 여백에 모인다. 오른쪽 위에 농도 범례가 있다. 마스크는 주황색, 마스크 안 히트는 자홍색. 샘플 사이 선(Trace = Lines)은 선택이고 기본은 꺼져 있다. **Classic**: 이전 화면 그대로. MCP `scope_canfd_eye_config`의 `render`, `palette`, `intensity`, `interp`(glow / dots / lines), `guides`로도 바꾼다. 펌웨어 0.4.8부터 표시 설정도 저장되어 마지막 상태로 시작한다(아래 "설정 저장").
파형이 쌓이는 중에는 "No edges" 대신 회색 "Accumulating..."이 보인다("No edges"는 아직 시험한 파형이 없거나 32번 연속 에지가 없을 때만).
지속(persistence), 리밋 라인, 판정 기준, 시험 길이, 히스테리시스·밴드 같은 나머지 설정은 MCP 도구로만 바꾼다.

터치와 MCP는 **같은 설정 하나**를 쓴다. 터치의 모든 변경은 MCP `EYE_SET_CFG`와 같은 펌웨어 함수를 거치므로
바로 다음 `scope_canfd_eye_config`(읽기)에 보인다. 나중에 바꾼 쪽이 이긴다.
MCP 명령이 오면 열려 있던 설정 화면은 Back을 누른 것처럼 닫힌다(다른 메뉴와 같은 규칙).

### 3.11 화면 그림 저장 (`scope_save_picture`)

스코프의 MENU > Save picture 버튼을 원격으로 누르는 것과 같다. 지금 화면이 스코프 SD 카드의 `pictures/N.bmp`로
저장되고(800 x 480, 768,070바이트), 스코프의 그림 보기 목록에도 들어간다. 응답에 파일 이름이 나온다.

```
scope_save_picture {}
→ {"file": "pictures/7.bmp", "bytes": 768070, ...}
```

- 그림은 스코프 카드에 남는다. PC에서 바로 보려면 `scope_screenshot`(PNG)을 쓴다.
- 메뉴가 열려 있으면 먼저 닫히고, 그 아래 화면이 저장된다. 저장 뒤 "File saved successfully"가 0.7초 보인다(그림에는 안 들어간다).
- 실패하면 스코프 메시지가 그대로 온다: SD 카드 없음, 카드 가득 참, 목록 가득 참(1000장), 그림·파형 보기 화면이 열려 있음.
- 버튼과 같은 파일 시스템(FatFs) 경로만 쓴다. 부트 영역·설정 섹터(카드 앞 8 MiB)는 건드리지 않는다.
- 펌웨어 프로토콜 1.37 이상이 필요하다.

### 3.12 스코프 재부팅 (`scope_reboot`)

**재부팅(REBOOT)**: 스코프가 스스로 다시 시작한다. 워치독(watchdog, 멈춤 감시 타이머)으로 칩을 리셋한다.
그러면 SD 카드의 부팅 순서가 처음부터 다시 돌고, 카드 750번 섹터의 펌웨어가 실행된다.
새 펌웨어를 카드에 쓴 뒤 전원을 손으로 껐다 켜지 않아도 된다.

tier 3이라 **두 번** 불러야 한다.

AI에게:

> 스코프 재부팅해줘.

1번째 호출(아무 일도 안 일어난다, 토큰만 받는다):

```json
scope_reboot {}
```

응답 예:

```json
{"confirmation_required": true, "token": "1a2b3c4d", "summary": "restart the scope (fw ... now); next boot: boot mode 4: the boot menu, ... preselected; ...; the USB port drops"}
```

2번째 호출(같은 인자 + 토큰, 120초 안에):

```json
scope_reboot {"confirm_token": "1a2b3c4d"}
```

다른 인자: `save_settings`(기본 true, 재부팅 전에 설정을 카드에 저장), `delay_ms`(0~5000),
`wait`(기본 true, 돌아올 때까지 기다림), `timeout_s`(기본 30, 최대 120).

부트 모드 바이트를 바꾸고 싶을 때만(영구 변경, 토큰 2개):

```json
scope_reboot {"set_boot_mode": "open_firmware"}
scope_reboot {"set_boot_mode": "open_firmware", "confirm_token": "...", "boot_mode_token": "..."}
```

`set_boot_mode`: `"open_firmware"`(값 0) 또는 `"menu_then_open_firmware"`(값 4). 부트 모드는 4장에서 설명한다.

보게 될 것:

- USB가 잠깐 끊긴다. 스코프 화면이 꺼졌다가 부트 메뉴(모드 4)가 잠깐 보이고, 오픈 펌웨어가 저절로 뜬다.
- 응답에 새 펌웨어 버전·빌드가 나온다. 벤치에서는 7.9초 만에 돌아왔다.
- 버전·빌드가 이전과 같으면 "came back with the same firmware version and build" caveat가 붙는다.
- 카드 750번에 올바른 이미지가 없으면 재부팅을 거절한다.

---

## 4. 펌웨어 업데이트 방법

### 4.1 SD 카드 구조

스코프는 SD 카드 앞부분의 정해진 **섹터**(512바이트 단위 칸)에서 부팅 프로그램을 읽는다.
이 영역은 파일 시스템(FAT32) 앞에 있어서 PC 탐색기에서 보이지 않는다.

| 섹터 | 내용 | 메모 |
|---|---|---|
| 0 | MBR(파티션 표) | 건드리지 않는다 |
| 16 ~ 79 | 부트로더(bootloader) | 스코프가 켜지면 가장 먼저 도는 프로그램 |
| 80 ~ 707 | 업데이터(updater) | |
| 708 | 캘리브레이션(보정값) | **잃으면 보정 마법사를 다시 해야 한다** |
| 709 | 스코프 설정 | |
| 710 | 화면/터치 설정 + **부트 모드 바이트**(오프셋 31, 0부터 셈) | |
| 750 ~ | 스코프 펌웨어(오픈 펌웨어 이미지) | 업데이트할 곳은 여기뿐 |
| 16384 ~ | FAT32 파티션(사진·파형 저장) | 8 MiB 위치부터 |

> **절대 하지 말 것**: 릴리스의 SD 패키지 전체를 `dd`로 카드에 쓰지 않는다.
> 패키지 안의 708~710 자리는 0으로 차 있어서, 캘리브레이션·설정·부트 모드가 모두 지워진다.
> 업데이트는 항상 750번 섹터에 스코프 이미지만 쓴다.

### 4.2 부트 모드 바이트 (0과 4)

섹터 710의 오프셋 31 바이트(0부터 셈)가 "켜질 때 무엇을 실행할지"를 정한다
(`firmware/tools/make_sd_image.py` 설명, `protocol.boot_path` 기준).

| 값 | 뜻 |
|---|---|
| 0 | 메뉴 없이 바로 오픈 펌웨어(섹터 750) |
| 1 | 원래(stock) FNIRSI 펌웨어 |
| 2 | FEL(칩의 USB 복구 모드) |
| 3 | 업데이터(섹터 80) |
| 4 이상 | 터치 부트 메뉴를 보여 준다. 미리 선택된 항목은 `값 & 3`. **4면 오픈 펌웨어가 선택된 상태** |

쉽게 말하면:

- **0**: 켜면 곧장 오픈 펌웨어. 메뉴가 안 보인다.
- **4**(보통 카드): 켜면 메뉴가 잠깐 뜨고, 아무것도 안 누르면 몇 초 뒤 오픈 펌웨어가 저절로 시작한다.
  필요하면 그 사이에 원래 펌웨어나 FEL을 고를 수 있다. 그래서 4가 더 안전하다.

재부팅(REBOOT)은 이 바이트를 바꾸지 않는다. 읽어서 "다음 부팅이 어디로 가는지"만 알려 준다.
1·2·3으로 가면 USB가 돌아오지 않는다.

### 4.3 준비

1. 펌웨어를 빌드한다(`firmware/scope`에서 `make gcc10`). 결과물: `firmware/scope/build-gcc10-pc/fnirsi_1013d.bin`.
   자세한 건 [development.md](development.md).
2. 스코프를 USB로 PC에 연결하고 오픈 펌웨어가 돌고 있어야 한다.
3. **AI 에이전트의 MCP 서버를 잠시 멈춘다.** 시리얼 포트는 한 프로그램만 쓸 수 있다.
   (MCP 서버는 30초 동안 쓰지 않으면 포트를 놓는다. `FNIRSI_MCP_IDLE_CLOSE_S`)
4. 포트는 자동으로 찾는다(USB ID `1209:0001`). 못 찾으면 `--port /dev/cu.usbmodemXXXX`처럼 직접 준다.

### 4.4 USB로 업데이트하기 (`fnirsi1013d-sd`)

카드를 빼지 않고 USB로 쓴다. 저장소 체크아웃 안에서 실행한다고 가정한다.

**1) 카드 상태 확인**

```
fnirsi1013d-sd info
fnirsi1013d-sd info --verify
```

보게 될 것(형식 예시, 숫자는 카드마다 다르다):

```
card 31116288 sectors (15193 MiB), partition at 16384, write window [16, 16384), stage ... B
  sector 16: eGON.BT0, length ..., checksum 0x........, checksum ok
  sector 80: eGON.EXE, ...
  sector 750: eGON.EXE, length 871424, checksum 0x........, checksum ok
```

`--verify`는 카드 위 이미지의 체크섬을 다시 계산한다. `checksum ok`이면 정상이다.

**2) 리허설(dry run): 아무것도 쓰지 않는다**

```
fnirsi1013d-sd write firmware/scope/build-gcc10-pc/fnirsi_1013d.bin --sector 750 --dry-run
```

보게 될 것:

```
plan: 1702 sectors at 750 in ... piece(s), flags 0x0
dry run: the firmware would accept this write; nothing written
```

(871,424 바이트 이미지 = 1702 섹터. 숫자는 이미지 크기에 따라 다르다.)

**3) 실제 쓰기**

```
fnirsi1013d-sd write firmware/scope/build-gcc10-pc/fnirsi_1013d.bin --sector 750 --yes
```

- `--yes`가 없으면 "a real write needs --yes (try --dry-run first)"로 거절한다.
- 그 다음 **직접 타자로 확인 문구를 입력**해야 한다. 키보드(표준 입력, stdin)에서 읽는다.

```
type 'WRITE 1702@750' to write the card: WRITE 1702@750
```

  문구는 `WRITE <섹터 수>@<시작 섹터>` 형식이다. 화면에 나온 그대로 입력한다. 다르면 "not confirmed; nothing written".

- 쓰기 전에 그 자리의 원래 내용을 **백업**하고 검증한다.

```
backup verified: backups/sdcard/sd_750-2452_20261219-224828.bin sha256 ...
written .../871424 B
...
written and read back identically: write ... s, compare ... s, total ... s
```

- 마지막 줄 "written and read back identically"는 다시 읽어서(read-back) 한 바이트도 다르지 않다는 뜻이다.
- 실패하면 `FAILED:`로 시작하는 한 줄이 나오고 종료 코드 7(인자 오류는 2)이다.

백업 폴더:

- 기본: 저장소 체크아웃의 `backups/sdcard/`(체크아웃에서 실행할 때).
- `--backup-dir <폴더>`로 바꿀 수 있다. wheel로 설치해서 체크아웃 밖에서 실행하면 `--backup-dir`가 필수다.
- 파일 이름: `sd_<시작>-<끝>_<날짜-시각>.bin`. 이 벤치에서는 워크트리 위 작업 폴더의 `backups/`에
  `sd_750-2394_...bin`, `sd_750-2452_...bin`이 남아 있다.

**4) 새 펌웨어로 다시 시작**

실행 중인 펌웨어에 REBOOT가 있으면(프로토콜 1.36 이상, caps `REBOOT`), 쓰기와 재시작을 한 번에 한다.

```
fnirsi1013d-sd write firmware/scope/build-gcc10-pc/fnirsi_1013d.bin --sector 750 --yes --reboot
```

- 검증된 쓰기 뒤에 스코프를 재시작하고, 포트가 돌아오길 기다린 뒤 새 버전·빌드를 출력한다.
- 기다리는 시간은 `--reboot-timeout`(기본 30초).
- `--dry-run`과 `--reboot`는 함께 못 쓴다.

같은 일을 `fnirsi1013d-flash`로도 할 수 있다(이미지 기본값이 위 빌드 결과물이다).

```
fnirsi1013d-flash --persist-only --reboot
```

### 4.5 처음 한 번은 전원을 손으로 껐다 켠다

지금 스코프에서 도는 펌웨어에 아직 REBOOT가 없으면(예: 릴리스 0.4.4, 프로토콜 1.32), `--reboot`는 쓸 수 없다.

```
FAILED: --reboot: firmware 0.4.4 has no REBOOT (protocol 1.36); nothing written
```

이때는 이렇게 한다.

1. `--reboot` 없이 쓴다: `fnirsi1013d-sd write ... --sector 750 --yes`
2. 스코프 전원을 손으로 끄고 다시 켠다.
3. 부트 메뉴가 뜨면(모드 4) 기다리거나 오픈 펌웨어를 누른다.
4. 새 펌웨어가 뜨면 그다음부터는 `--reboot`와 `scope_reboot`를 쓸 수 있다.

### 4.6 업데이트 후 확인

AI에게:

> 스코프 정보 알려줘.

```json
scope_info {}
```

펌웨어 버전·빌드, 프로토콜 버전(1.36), caps 목록에 `UI_CONTROL`, `UI_DISPLAY`, `CANFD_EYE`, `REBOOT`가 보이면 이 브랜치의 기능이 모두 들어간 것이다.

---

## 5. 복구 방법

### 5.1 업데이트 후 스코프가 부팅하지 않을 때

먼저 침착하게. 캘리브레이션(708)·설정(709)·부트 모드(710)는 750번 쓰기로 건드리지 않았다.
보통은 750번의 이미지만 되돌리면 된다.

**A. 부트 메뉴는 뜨는 경우(모드 4)**

- 메뉴에서 원래(stock) 펌웨어를 골라 스코프 자체가 살아 있는지 확인할 수 있다.
- 오픈 펌웨어만 안 뜨는 것이면 아래 B로 이미지를 되돌린다.

**B. 카드를 Mac에 꽂아 백업으로 되돌리기**

1. 스코프 전원을 끄고 SD 카드를 뺀다. 카드 리더로 Mac에 꽂는다.
2. 카드의 장치 이름을 찾는다.

```
diskutil list external
```

보게 될 것: `/dev/disk4 (external, physical)` 같은 줄과 그 아래 FAT32 파티션.
크기를 보고 **반드시 SD 카드가 맞는지** 확인한다. 잘못 고르면 다른 디스크를 망가뜨린다.

3. 파티션 마운트를 해제한다(꺼내기가 아니라 마운트만 해제).

```
diskutil unmountDisk /dev/disk4
```

4. 마지막으로 정상이던 이미지 백업을 750번에 쓴다. 백업 파일은 `fnirsi1013d-sd`가 쓰기 전에 남긴
   `sd_750-..._....bin`이다. `--scope`는 파일 앞의 eGON 헤더를 검사하고 그 길이만큼만 쓴다.

```
sudo python3 firmware/tools/make_sd_image.py write --device /dev/disk4 --scope <백업 폴더>/sd_750-2394_20261219-213425.bin --dry-run
sudo python3 firmware/tools/make_sd_image.py write --device /dev/disk4 --scope <백업 폴더>/sd_750-2394_20261219-213425.bin
```

- 실제 쓰기 때는 "Type the device path again to confirm:"이 나온다. `/dev/disk4`를 그대로 입력한다.
- 쓰기 전에 섹터 0부터 쓰는 영역 끝까지를 `--backup-dir`(기본: 저장소의 `backups/`)에 백업한다.
- 끝에 "written and verified"가 나오면 성공이다.
- 부트 모드만 고칠 때: `--boot-mode 4`(섹터 710의 오프셋 31 바이트만 바꾸고 나머지는 그대로 둔다).

5. `diskutil eject /dev/disk4`로 꺼내고 스코프에 꽂아 켠다.

`[미검증]` 이 문서의 Mac 명령 순서(`/dev/diskN` 사용, `sudo`)는 이 문서를 쓰면서 실제로 실행해 보지 않았다.
`make_sd_image.py`의 설명은 Linux(`/dev/sdX`)와 Windows만 예로 든다. 처음엔 꼭 `--dry-run`부터 한다.

**C. 카드를 빼지 않는 방법(참고)**

- 오픈 펌웨어가 하나라도 뜨면, USB로 백업을 다시 쓸 수 있다:
  `fnirsi1013d-sd write <백업 파일> --sector 750 --yes` 또는 `fnirsi1013d-flash --restore <백업 파일>`
  (`--restore`는 파일 이름 `sd_<시작>-<끝>_...bin`에 적힌 섹터에 되쓴다).
- 부트 메뉴에서 FEL을 고르면 `fnirsi1013d-flash --no-fel`로 이미지를 RAM에 올려 실행할 수 있다(`sunxi-fel` 필요).
  `[미검증]` 이 Mac에서 `sunxi-fel` 경로는 시험하지 않았다. 자세한 건 [development.md](development.md).

### 5.2 FPGA 플래시는 건드리지 않는다

- **FPGA**는 스코프 안에서 ADC 데이터를 받고 트리거를 거는 칩이다. 그 설정 파일(**비트스트림**, 0x153F)은
  보드 위 작은 플래시 칩(25Q80)에 들어 있다.
- 펌웨어 업데이트(SD 카드)는 이 칩을 **전혀 건드리지 않는다.** 이 문서의 어떤 절차도 FPGA 플래시를 쓰지 않는다.
- FPGA 플래시를 다시 쓰려면 SPI 프로그래머와 납땜한 헤더가 필요하다. 필요할 때만, [guide/install.md](guide/install.md)와
  [hardware-prep.md](hardware-prep.md)를 따른다.
- 원래(stock) 펌웨어로 돌아가려면 처음에 떠 둔 FPGA 백업이 필요하다. 이 벤치의 백업은 작업 폴더의 `backups/`에
  `20261219_fpga-flash_A.bin`, `..._B.bin`(두 번 읽어 같은지 확인한 것), `..._after-0x153f.bin`으로 있다.
  지우지 않는다.

### 5.3 원래 v0.4.4 릴리스 파일

- 원본: GitHub 저장소 releases 페이지의 v0.4.4
  (`fnirsi_1013d-fw-0.4.4.bin`, `fnirsi_1013d-sdtools-0.4.4.zip`, `fnirsi_1013d-fpga-al3-0x153f-flash1m.bin`,
  `fnirsi1013d-0.4.4-py3-none-any.whl`, `SHA256SUMS`, `BITSTREAMS.md`).
- 이 벤치의 사본: 작업 폴더의 `dl-v0.4.4/`.
- 받은 파일은 `sha256sum -c SHA256SUMS --ignore-missing`로 확인한다. Mac에서는 `shasum -a 256 <파일>`의 결과를
  `SHA256SUMS`의 값과 눈으로 비교해도 된다.
- 0.4.4로 되돌리려면 `fnirsi_1013d-fw-0.4.4.bin`을 750번에 쓴다(4.4절과 같은 방법). 0.4.4에는 REBOOT가 없으므로
  그 뒤로는 전원을 손으로 껐다 켜야 한다.

---

## 6. 알려진 한계·미검증

솔직하게 적는다. 아래 항목은 "코드와 호스트 테스트는 있지만 실제 스코프에서 충분히 확인하지 않은 것"이다.

**CAN FD 아이 (P4)**

- `[미검증]` 실제 CAN FD 버스로 시험하지 않았다. 실제 스코프에서는 **1 kHz 사각파**로만 돌려 봤다
  (카운터가 실시간으로 늘어나는 것까지 확인).
- `[미검증]` 터치 경로(브랜치 `canfd-ui`: CTRL > Display > CAN FD eye, 아이 화면 버튼, 설정 화면)는 호스트 테스트만 통과했다.
  실제 화면에서의 버튼 위치·터치 좌표, 글꼴, 읽기 쉬움, 버튼 줄이 지도 아래쪽(약 -850 mV 아래, 차동 기본 범위)을 가리는 정도,
  Exit 직후 측정 카드·슬라이더 줄이 다시 그려지는지는 스코프에서 확인해야 한다. 화면 사진은 아직 없다.
- `[미검증]` Auto setup(브랜치 `canfd-render`, 펌웨어 0.4.5): 호스트 테스트·시뮬레이터만 통과. 실제 FPGA에서 200 MS/s·16,382 샘플·Auto 트리거 조합,
  실제 버스에서 두 레벨 찾기(차동·CANH·CANL, 트래픽 없음), 트리거 레벨 쓰기, 화면 한 줄 위치는 스코프에서 확인해야 한다.
- `[미검증]` 데이터 속도 자동 인식(브랜치 `canfd-render`, 펌웨어 0.4.6): 호스트 테스트·시뮬레이터(1/2/4/5/8M, 링잉·지터·노이즈·속도 오차 2 %, 잘못된 설정값에서 시작)만 통과. 실제 CAN FD 버스(8M)에서 몇 번 캡처에 맞춰지는지, 표시 줄 길이, 직접 정한 값과 버스가 다를 때의 경고는 스코프에서 확인해야 한다. 설정 영속화(재부팅 후에도 data_bps 유지)는 구현하지 않았다: 후보는 설정 섹터 709의 비어 있는 워드(204~206 추정)이며 조사 결과는 `docs/plans/canfd-eye-render.md` 10장.
- `[미검증]` 레코드 시작 가드(펌웨어 0.4.15, 프로토콜 1.39 불변): 호스트 테스트, 실제 캡처 재생(120 + 40 + 300개), 시뮬레이터만 했다. 실패 버스에서 기둥과 TIE 이상치가 사라지는지는 스코프에서 확인하지 못했다. 앞 2샘플 오염의 원인은 FPGA 쓰기 정지가 레코드 끝보다 늦어 링의 가장 오래된 워드를 덮어쓰는 것이라는 추정이다(실기 미측정).
- `[미검증]` ACK 에지 필터·유효성 게이트(펌웨어 0.4.14, 프로토콜 1.39): 호스트 테스트, 합성·실제 캡처 재생, 시뮬레이터만 했다. 실패 버스의 기둥이 사라지는지는 스코프에서 확인하지 못했다. T/10 한계와 게이트 수치는 설계값이다.
- `[미검증]` 신호 품질 배지·상세 창(펌웨어 0.4.13, 프로토콜 1.38): 호스트 테스트, 호스트에서 그린 화면(eye_view.c), 실제 캡처 재생만 했고 스코프 화면에서는 보지 못했다. 등급 기준값(마진 20 %, 폭 0.80 / 0.75 UI, 높이 70 %, TIE 20 % UI)은 표준에서 온 값이 아닌 권장 시작값이다. 반사 거리는 5 ns/m 가정이다.
- `[미검증]` 실행 중 레벨 재측정(펌웨어 0.4.12): 호스트 테스트·시뮬레이터(2.3 → 2.97 → 2.3 V)·실캡처 재생만 했고 스코프에서는 확인하지 않았다.
- `[미검증]` 표시 범위 자동·수동 유지(펌웨어 0.4.11): 호스트 테스트·시뮬레이터(2.3 / 2.97 / 4.0 V)만 통과. 실제 종단 한쪽 제거 버스에서 확인해야 한다.
- `[미검증]` Glow 커널 k(펌웨어 0.4.10): 호스트 테스트·실제 캡처 300개 오프라인 비교만 했고 스코프 화면에서는 확인하지 않았다.
- `[미검증]` Auto 프리트리거 확대와 속도 감시(펌웨어 0.4.9): 호스트 테스트·시뮬레이터만 통과. 실제 스코프의 프리트리거(500 kb/s에서 3,216)와 실제 버스의 속도 전환 추종, 오탐(정상 버스에서 불필요한 재추정)이 없는지는 스코프에서 확인해야 한다.
- `[미검증]` Auto의 마스크 자동 중심과 phase 자동 전환(펌웨어 0.4.7): 호스트 테스트·시뮬레이터만 통과. 실제 8M 버스에서 마스크가 0.9~1.5 V 부근에 서고 히트가 0 근처인지, phase가 data로 바뀐 뒤 파형 수, 표시 줄 길이(88자 이내)는 스코프에서 확인해야 한다.
- `[미검증]` 속도 프리셋(펌웨어 0.4.6): 표의 값은 엔지니어링 시작값이고 호스트 테스트·시뮬레이터만 통과했다. 실제 4/5/8 Mb/s 버스에서 이 값이 적절한지(샘플 포인트, 허용 비율, 마스크 폭), 미리보기 창의 글자 크기·버튼 위치, 속도 줄을 한 단계씩 올릴 때마다 창이 뜨는 번거로움, `(hand)` 표시 길이는 스코프에서 확인해야 한다.
- `[미검증]` 전압 기본값(임계값, 밴드, 마스크)과 관례적인 샘플 포인트(nominal 80 %, data 75 %)는
  ISO 11898-2 원문과 대조하지 않았다. 출처 미확인 기본값이다. 마스크는 사용자가 정하는 금지 영역이지 표준 적합성 마스크가 아니다.
- 하드웨어 한계: 8비트 ADC, 약 30 MHz 대역폭, 채널당 200 MSa/s, 한 캡처 16,382 샘플, 시리얼 트리거 없음.
  데이터 속도 약 5 Mbit/s 이상이면 비트당 샘플이 너무 적다.

**REBOOT**

- 실제 스코프에서 **한 번** 확인했다: 7.9초 만에 돌아왔고, 부트 모드 4에서 메뉴가 저절로 오픈 펌웨어를 시작했다.
- 반복 시험(여러 번 연속, 부트 모드 0)은 아직 없다.

**화면 제어 (P1, P2)**

- X-Y는 CH2가 켜져 있어야 한다.
- Roll은 느린 스트림으로 그린다. 빠른 신호를 roll로 보면 **에일리어싱**(실제와 다른 느린 가짜 파형)이 보일 수 있다.
  빠른 신호는 보통 Scope 화면으로 본다.
- `[미검증]` 실제 스코프에서 아직 확인하지 않은 것: UI Average, Always 50 %, MATH, 측정 카드(`scope_cards`),
  밝기(`grid_brightness`, `screen_brightness`), 레코드 위치(`record_position`).
- 실제 스코프에서 확인한 것: 커서(화면에 T / F / Y 값 표시).

---

## 7. 자주 겪는 문제 (FAQ)

**Q. 도구가 "this firmware does not report caps bit 30 CANFD_EYE"라며 거절한다.**
A. 스코프의 펌웨어가 이 브랜치 이전 것이다. 4장대로 업데이트하고 `scope_info`로 caps를 확인한다.
`scope_view` 등도 같은 이유로 거절될 수 있다(caps bit 28 / 29).

**Q. `fnirsi1013d-sd`가 "cannot connect"나 "no scope serial port (1209:0001) found"를 낸다.**
A. MCP 서버나 다른 프로그램이 포트를 잡고 있을 수 있다. 에이전트를 잠시 멈추거나 30초 기다린다.
USB 케이블과 스코프가 오픈 펌웨어로 떠 있는지 확인한다. 그래도 안 되면 `--port`로 포트를 직접 준다.

**Q. `fnirsi1013d-sd write`가 "a real write needs --yes"라고 한다.**
A. 의도된 안전장치다. 먼저 `--dry-run`, 그 다음 `--yes`를 붙여 실행하고 확인 문구를 입력한다.

**Q. "pass --backup-dir"가 나온다.**
A. 저장소 체크아웃 밖(wheel 설치)에서 실행해서 기본 백업 폴더가 없다. `--backup-dir ~/fnirsi-backups`처럼 준다.

**Q. 확인 문구를 넣었는데 "not confirmed; nothing written".**
A. 화면에 나온 `WRITE <수>@<섹터>`와 글자 하나까지 같아야 한다. 아무것도 쓰지 않았으니 다시 하면 된다.

**Q. 재부팅 뒤 USB가 돌아오지 않는다.**
A. 부트 모드 바이트가 1·2·3이면 오픈 펌웨어로 가지 않는다(원래 펌웨어, FEL, 업데이터).
스코프 화면을 보고, 필요하면 카드를 Mac에서 `make_sd_image.py write --device ... --boot-mode 4`로 고친다(5장).
`--reboot-timeout`이 너무 짧았을 수도 있다.

**Q. `scope_reboot`를 불렀는데 아무 일도 안 일어난다.**
A. 정상이다. 첫 호출은 토큰만 준다. 같은 인자에 `confirm_token`을 붙여 120초 안에 다시 부른다.

**Q. roll을 켜려는데 거절된다.**
A. 호스트 단일 캡처가 대기 중이면 roll과 스펙트럼 전환이 거절된다. `scope_acquisition_control {"action": "stop"}` 후 다시 한다.

**Q. 스펙트럼 span을 바꾸려는데 거절된다.**
A. span과 centre는 스펙트럼이 화면에 있어야 한다. `"mode": "spectrum"`을 같이 준다.

**Q. 아이 화면에서 원래 화면으로 돌아가고 싶다.**
A. 화면 오른쪽 아래 **Exit**, 또는 CTRL > Display > Normal. MCP로는 `scope_canfd_eye_control {"action": "exit"}`.
데이터는 그대로 읽을 수 있다.

**Q. 아이 카운터가 늘지 않는다.**
A. 스코프가 RUN이어야 한다(`scope_acquisition_control {"action": "run"}`). `pause` 상태면 `resume`.

**Q. 화면이 거의 검다.**
A. `screen_brightness`를 0 근처로 했을 수 있다. `scope_display {"screen_brightness": 80}`.

**Q. 내가 터치로 바꾼 설정을 AI가 되돌렸다(또는 반대).**
A. 둘은 같은 설정을 공유하고 나중에 바꾼 쪽이 이긴다. AI에게 현재 상태를 인자 없이 읽어 보라고 한다.

---

## 8. 용어집

| 용어 | 뜻 |
|---|---|
| 오실로스코프(스코프) | 전압을 시간에 따라 그려 주는 측정기 |
| 펌웨어 | 기기 안에서 도는 프로그램 |
| 오픈 펌웨어 | 이 저장소에서 만든, SD 카드에서 부팅하는 펌웨어 |
| stock 펌웨어 | 제조사 원래 펌웨어. 스코프 내부 플래시에 그대로 있다 |
| MCP | AI가 외부 프로그램의 도구를 부르는 표준 방식 |
| MCP 서버 | `fnirsi1013d-mcp`. 스코프 기능을 AI 도구로 내놓는 PC 프로그램 |
| 도구(tool) | AI가 부를 수 있는 기능 하나. 예: `scope_view` |
| tier | 도구의 안전 등급. 0 읽기, 1 설정 변경, 3 확인 토큰 필요 |
| 확인 토큰 | tier 3 도구를 실제로 실행하려면 다시 보내야 하는 8자리 값. 120초 유효 |
| 프로토콜 1.36 | PC와 스코프가 USB로 주고받는 명령 규약의 버전 |
| caps 비트 | 펌웨어가 지원 기능을 알리는 플래그. 28 UI_CONTROL, 29 UI_DISPLAY, 30 CANFD_EYE, 31 REBOOT |
| CH1, CH2 | 스코프의 입력 채널 1, 2 |
| RUN / STOP | 스코프가 계속 측정 중 / 멈춤 |
| 트리거 | 파형을 화면에 고정하는 기준 조건(예: 전압이 올라가며 어떤 값을 지날 때) |
| div(칸) | 화면 격자 한 칸 |
| FFT | 시간 파형을 주파수 성분으로 바꾸는 계산 |
| 스펙트럼 / 워터폴 / 밀도 | 주파수별 세기 / 그것을 시간 순으로 쌓은 것 / 자주 나온 정도를 색으로 |
| 디지털 포스퍼 | 자주 지나간 픽셀을 밝게 그리는 잔상 표시 |
| Roll | 파형이 화면을 계속 흘러가는 느린 표시 |
| X-Y | CH1을 가로, CH2를 세로로 그리는 표시 |
| 에일리어싱 | 샘플이 너무 드물어 실제와 다른 느린 가짜 파형이 보이는 현상 |
| 커서 | 화면의 기준선. 두 선 사이의 시간·전압 차이를 읽는다 |
| REF | 찍어 둔 기준 파형 |
| MATH | 두 파형의 합·차·곱·나눗셈 파형 |
| 측정 카드 | 화면 아래의 측정값 상자 |
| CAN / CAN FD | 차량용 통신 버스 / 데이터 구간이 더 빠른 확장판 |
| CANH, CANL | CAN 버스의 두 선 |
| 아이 다이어그램 | 비트를 겹쳐 그린 눈 모양 그림. 많이 열릴수록 좋은 신호 |
| UI | 한 비트의 시간 |
| 마스크 | 아이 가운데의 금지 영역. 파형이 닿으면 hit |
| 샘플 포인트 | 수신기가 비트 값을 읽는 위치(비트 길이의 %) |
| 섹터 | SD 카드의 512바이트 단위 칸 |
| 부트로더 | 전원이 켜지면 가장 먼저 도는 작은 프로그램(섹터 16) |
| 부트 모드 바이트 | 섹터 710의 오프셋 31 바이트(0부터 셈). 켤 때 무엇을 실행할지 정한다(0 바로 오픈 펌웨어, 4 메뉴 후 오픈 펌웨어) |
| eGON | 이 칩(Allwinner F1C100s)이 부팅 이미지에 쓰는 헤더 형식 |
| dry run | 리허설. 검사만 하고 아무것도 쓰지 않는다 |
| read-back 검증 | 쓴 뒤 다시 읽어 똑같은지 비교하는 것 |
| 워치독 | 멈춤을 감시하는 타이머. REBOOT는 이것으로 칩을 리셋한다 |
| FEL | 칩에 내장된 USB 복구 모드 |
| FPGA / 비트스트림 | ADC 데이터를 다루는 칩 / 그 칩의 설정 파일(0x153F). 업데이트 때 건드리지 않는다 |
| 캘리브레이션 | 채널별 보정값(섹터 708). 잃으면 보정 마법사를 다시 한다 |

더 자세한 영어 자료: [mcp-tools.md](mcp-tools.md)(도구와 안전 등급), [protocol.md](protocol.md)(프로토콜 76~79행),
[glossary.md](glossary.md)(신호 경로 용어), [guide/install.md](guide/install.md)(설치),
[plans/canfd-eye-design.md](plans/canfd-eye-design.md)(CAN FD 아이 설계).
