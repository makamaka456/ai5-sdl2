# 인계: 노노무라 병원 사람들(XP판) 런처 포팅 (2026-11-29)

목표: 노노무라를 엔진(ai5-sdl2)에서 타이틀 → 본편 → 엔딩까지 돌게 하고, 런처에 올려 APK로 낸다.
먼저 읽을 것: `CLAUDE.md`, `docs/analysis-nonomura-dk4-ko.md` 1장(이미 아는 것). 보고·질문·커밋 설명은 한국어.
게임 파일은 비공개 저장소 릴리즈 `nonomura`(zip, 한글패치 RC1.6 적용판)에 있고, 작업 공간 `/home/user/gamedata/nonomura`에 풀려 있을 수 있다. 공개 저장소에 게임 파일·한글표를 넣지 않는다.
원본 비교는 이 작업 공간에서 못 한다(Wine 즉시 꺼짐). 로컬 PC 세션이 나중에 폰과 원본을 비교한다 → 그때 쓸 "장면 → 대본 이름 → 가는 방법" 표 10개를 문서에 남길 것.

## 도구 사용 가능 여부 (2026-11-29 확인)
- Ghidra 11.2.1(`analyzeHeadless`, /opt/kr-tools): 됨. 이전 풀이 결과가 있었다 → 없으면 `tools/re/DecompileAll.java`로 다시 만든다(`-import AI5WIN.exe -postScript DecompileAll.java`).
- objdump·gdb: 됨. mesdis·arcdump: `tools/re/`에서 빌드(`/tmp/re/`에 빌드본이 있을 수 있음).
- craft-anything: "Clean room" 상태라 실행 파일 안은 못 읽음(Deep mode는 사용자 승인 필요).
- rea: Ghidra 12.2 이상이 필요해 지금은 못 씀(11.2.1만 있음).
- 규칙: craft-anything을 rea보다 먼저. 이 게임은 Ghidra 직접 실행으로 충분하다고 판단.

## 지금까지 확인한 것 (이번 세션)
- 대본 123개 + `LIBLARY.LIB`를 모두 풀어 봄: `arcdump mes.arc` 목록 → 항목 추출 → `mesdis nonomura X.MES`.
- 원본 System 분기 `FUN_004216a0`(0~0x1d)은 꽃과뱀과 같은 구조. 번호마다 게임 객체 가상함수(+0x10, +0x14, +0x18 …)로 넘어간다. 뜻은 가상함수를 따라가 확정해야 함(아직 안 함).
- 대본이 쓰는 System 함수 횟수(전체 대본, LIBLARY 제외): [7](2) 음성 5565, [19](2) 백로그 19021, [24](1) 4064, [24](4) 2561, [3](0/1) 각 7600여 .ax, [25](0) 그림 1331, [9] 641, [8](0) 650, [6](0) 719, [5](0) 442, [2](3) 81, [11](0·1) 205, [12](1) 168, [18](6·7) 27. Util은 0(216)·1(23)·9·10뿐.
- LIBLARY.LIB는 위 외에 [13][14][16][17][20][21][22][28]도 씀(대사창·메뉴 쪽으로 보이나 추측).
- MAIN.MES 흐름: 변수 초기화 → `[8](2,"liblary.lib")` → `[21](0,0/1/2,…)` 영역 → `Util(10,0)` → `Util(9,1)` → BGM `ayac_op.wav` → `[25](0,"op.gcc")` 로 오프닝(`opan.gcc`+`op.ax`) → `titlelogo.gcc` → `oplan.gcc`+`opl.ax` → `jump("start.mes")`. (`Util(10,0)`, `Util(9,1)`의 뜻은 확인해야 함)
- 꽃과뱀 모듈을 그대로 붙이면 `[21]`에서 막히고 MAIN이 반복된다(전에 시험, 되돌림). 번호 뜻이 다르다(그림 불러오기 꽃과뱀 [9] / 노노무라 [25]도 있음).
- 엔진에 이미 있음: 한글 표시(`sjis_remap_load_nonokr`), INI 읽기. 없음: `src/nonomura.c`, 런처 등록.

## 단계별 계획 · 추천 모델과 추론 수준
추론 수준(effort) = 생각 깊이. 어려운 단계만 Opus high로, 나머지는 내려서 크레딧을 아낀다.

| 단계 | 할 일 | 추천 | 어려움 |
|---|---|---|---|
| N1-1 | 대본 사용 함수 표 정리(번호·인자·횟수) — 위에 거의 끝남 | Sonnet 5.5 · low | 쉬움 |
| N1-2 | 원본 System 0~0x1d를 가상함수까지 따라가 뜻 확정, 번호→동작 표 | **Opus 5.5 · high** | 어려움 |
| N1-3 | libai5 `nonomura_tables` sysvar16/32 위치 확인·수정(꽃과뱀은 0x20b8+i*2 / 0x2154+i*4) | Opus 5.5 · medium | 중간 |
| N1-4 | LIBLARY.LIB 공통 서브(대사창·메뉴·저장)가 무엇을 부르는지 | Opus 5.5 · medium | 중간 |
| N2-1 | `src/nonomura.c` 뼈대 + [21] 영역·[25] 그림·[24] 화면 기록 | Opus 5.5 · medium | 중간 |
| N2-2 | 오프닝(.ax [3], [11] 그림 연산, 전환) → 타이틀 | **Opus 5.5 · high** | 어려움 |
| N2-3 | START.MES → 본편 한글 대사창·음성 | Opus 5.5 · medium | 중간 |
| N3-1 | 선택지·메뉴([13]~[16]·[20]·[22]) | **Opus 5.5 · high** | 어려움 |
| N3-2 | 저장/불러오기([4]·[26], `AI5_SAVE_DIR`) | **Opus 5.5 · high** | 어려움(꽃과뱀에서도 버그 가장 많았음) |
| N3-3 | 백로그 [19]·소리 [5][6][7]·INI [27] (꽃과뱀 코드 재사용) | Sonnet 5.5 · medium | 중간 |
| N3-4 | 엔딩·감상(CGMODE·SCENE·MUSIC.MES) | Sonnet 5.5 · medium | 중간 |
| N4-1 | 대본 123개 `AI5_REDIRECT_MES`로 바로 시작·무작위 클릭 자동 시험 | Haiku 5.5 · low | 쉬움 |
| N4-2 | 시험에서 나온 오류 원인·수정 | **Opus 5.5 · high** | 어려움 |
| N4-3 | 처음~엔딩 무작위 진행 1회 + 장면 비교표 10개 | Sonnet 5.5 · medium | 중간 |
| N5-1 | 런처 `LauncherActivity.GAMES` 등록(한글판 표시 파일 `NonoKR.dll`), `AppSettings.GAME_BUTTONS`(대본이 쓰는 키: [18] 사용처 확인) | Sonnet 5.5 · low | 쉬움 |
| N5-2 | CI APK·`CLAUDE.md`에 "노노무라 진행 상황"·이 문서 갱신(정식 릴리즈는 사용자와 상의) | Haiku 5.5 · low | 쉬움 |

## 지킬 것
- "됐다"는 스크린샷 증거가 있을 때만. 같은 방법 세 번 넘게 안 되면 멈추고 선택지를 묻는다.
- 새 게임 코드는 `src/nonomura.c`에만. 다른 게임 동작을 깨지 않는다.
- 끝났다고 말하는 기준: 타이틀·오프닝·본편 한글 대사 3장 이상·선택지·저장/불러오기 전후·엔딩 스크린샷, 대본 123개 시험 결과, CI APK 주소.
- 다음 할 일: **N1-2부터**.
