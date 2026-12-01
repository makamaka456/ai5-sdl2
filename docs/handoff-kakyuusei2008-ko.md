# 인계: 하급생(2008 윈도우판, 한글패치) 포팅 (2026-12-01 기준)

**새 방이면 이 문서를 먼저 읽는다.** 상세 분석(숫자·형식·원본 주소)은 `docs/analysis-kakyuusei2008-ko.md`. 규칙은 `CLAUDE.md`(보고·질문·커밋 설명은 한국어, "됐다"는 눈으로 확인한 증거(스크린샷) 있을 때만, 같은 방법 3번 넘게 반복 금지, 단계마다 한 일/확인 결과/남은 문제/다음 단계 + 추천 모델·난이도 표).

## 0. 사용자 결정·약속 (꼭 기억)
- 런처의 지금 `kakyuusei`(1998판, 엔진이 이미 지원)는 **다음 릴리즈에서 표시 이름만 "하급생 (1998)"** 로(ID 그대로). 이 2008판은 **새 ID `kakyuusei2008` = "하급생 (2008)"**.
- 2008판 게임 파일: 비공개 저장소 릴리즈 `Kakyuusei`의 `kakyuusei.zip`(사용자가 최신 한글패치판으로 교체함). 작업 공간 `/home/user/gamedata/kakyuusei2`(1.5GB; 디스크 부족하면 다른 게임 로컬 복사본을 지움 — 릴리즈에서 다시 받을 수 있음). **게임 파일·그림은 공개 저장소에 절대 안 올림.**
- 모델 전환: 사용자가 `/model`로 직접 바꾼다. 단계마다 추천 모델을 말할 것(아래 표).
- 새 동급생1 한글패치판도 사용자가 올리는 중(별도 작업, Sonnet 5.5 · medium).

## 1. 지금까지 (커밋 기준)
| 단계 | 내용 | 상태 |
|---|---|---|
| H1~H3 | 파일 목록, 대본 1016개 해석, EXE 정찰(Ghidra), `.MMO` 해독, data.arc 형식, 1998판 비교 → **노노무라 계열 대본 + 지도는 1998판 map.c 재사용** | 끝 |
| P1 | 게임 ID, `src/kakyuusei2008.c`(노노무라 `game_nonomura` 복사본을 생성자에서 만들고 덮어씀), libai5 `src/cg/mmo.c` | 끝 |
| P2 | 타이틀 메뉴 `Util(1000)` = `kakyuusei2008_title.c`, 저장 칸 정보 `[4](13)`, 메모리 배치(var4 8192), 작업 영역 주소, .ax 원본 서피스 8, 이름 입력(대본이 그림) | 끝 |
| P3-a | 대사창 = `kakyuusei2008_mesw.c`(창 B·얼굴 창 A·날짜·시간·돈 상자, 대사 끝 대기·새 쪽) | 끝(버튼 줄 클릭 등 아래 남은 것) |
| P3-b | 선택지 `Util(1,21,0)`, 오른쪽 클릭 메뉴(숨기기·지난 대사·환경 설정), 설정 화면 INI 키·볼륨 0~10, 불러오기 | 끝(모양은 우리 것) |
| P4-a | 지도 `Util(6,n)` = `kakyuusei2008_map.c` + `map.c`(`map_k2008`), DAT/PAL, 거리 지도 걷기 | 끝(실내 지도 등 아래) |

최신 커밋 15433e7. 실행: `ninja -C build && ./build/ai5 --game=kakyuusei2008 /home/user/gamedata/kakyuusei2` (PC). 시험 환경 변수: `K8_DEBUG_MES=1`, `K8_DEBUG_FACE=kao14.mmo`, `K8_DEBUG_MAP=1`, `AI5_TRACE=1`, `AI5_REDIRECT_MES="open.mes=01m.mes"` + `NN_TEST_LIB=1`(장면 바로 시작; `start.mes`가 아니라 `open.mes`를 바꿔야 상태가 맞음).

## 2. 남은 일 (단계 · 추천 모델 · 어디서 하나)
| 단계 | 내용 | 추천 모델 |
|---|---|---|
| **P4-b** | 저장 칸 화면 `Util(1200)`(CSlot, slot*.mmo)와 **게임 안 저장**(`[4](1,칸)`), 여자아이 목록 `Util(1210)`(CGirls), 스태프 롤 `Util(138)`, `Util(1100/1300/127/129/130/133/141/142)` 뜻 확인 | Opus 5.5 · high |
| **P4-c** | 달력 `Util(111)`(CCalendar), 시스템 메뉴(CPopUpMenu 대체: 저장·불러오기·타이틀로·끝내기 추가), 대화 상자(DIALOG*.MMO), 설정 화면 원본 모양 | Opus 5.5 · high |
| **P3 보충**(P4-b/c 때 함께) | 창 B 오른쪽 위 버튼 줄(지난 대사·자동·넘기기, EXE 0x434b90/0x434f50), 선택지 원본 모양(CMesWnd 선택 객체 못 찾음), 자동 진행의 음성 끝 대기, 창 안 선택 `Util(1,22/23/30/31)` | Opus 5.5 · high |
| **P4 지도 보충** | 건물 입장·이벤트(EVE) 반응, 실내 지도 FLOOR1~5·GROUND·TRAIN 읽기, 지도 위 상자 위치 원본 비교 | Sonnet 5.5 · medium (원본 비교는 사용자 PC 화면 필요) |
| **P5** | 감상 모드(`Util(138)` 엔딩·음악·CG), 엔딩 | Sonnet 5.5 · medium |
| **P6** | 대본 1016개 자동 시험(`AI5_REDIRECT_MES` 바로 시작 + 무작위 클릭, 노노무라 방식), 공략대로 진행 | Haiku 5.5~Sonnet 5.5 (시간 오래 걸림) |
| **P7** | 런처 등록(`LauncherActivity.GAMES`에 `kakyuusei2008`, 1998판 표시 이름 변경), 가상 버튼·패드(`AppSettings`), CMake 목록(`kakyuusei2008*.c` 이미 넣음) | Sonnet 5.5 · medium |
| **P8** | 릴리즈(스킬 `launcher-release`), 문서·스킬 갱신 | Sonnet 5.5 · medium |

## 3. 알아 둘 것 (함정)
- **노노무라를 건드렸으면 노노무라도 확인**: `src/nonomura.c`에 게임별 설정 함수를 추가해 두었다(`nonomura_set_layout`, `nonomura_use_kakyuusei2008_options`, `nonomura_set_ax_surface`, `nonomura_set_save_dir`, ms_* 내보내기). 기본값은 노노무라 그대로. 수정 뒤 `./build/ai5 --game=nonomura <노노무라 폴더>` 타이틀을 한 번 확인.
- `libai5`는 서브모듈(포크 브랜치 `claude/lucid-tesla-qpa0cp`): `mmo.c`·게임 ID는 서브모듈 쪽 커밋도 푸시해야 함(두 곳).
- 대본이 압축 안 된 아카이브(INI MesType=0): 도구에서 `arcdump`는 기본 LZSS를 풀어 깨진다 → `tools/test/k2008/arcall.c`(RAW 옵션)로 꺼냄.
- Ghidra 디컴파일은 작업 공간이 새로 시작되면 사라진다: `analyzeHeadless /tmp/kg/proj K08 -import AI5WIN.exe -postScript DecompileAll.java 출력.c`(약 15분, 비공개 저장소 `notes/ghidra/DecompileAll.java`), 개별 함수는 `tools/test/k2008/Dec2.java`(`-process AI5WIN.exe -noanalysis`), 클래스 가상함수표는 `rtti.py`. 원본 주소 메모는 analysis 문서에 있음.
- 시험 도구(스크린샷·마우스 구동): `tools/test/k2008/` (`run.sh`+`drive.py`+`t_*.py`; Xvfb :5, `xdotool`, 게임 창 crop 640x480+320+240). **작업자 재시작 때 Xvfb가 사라지므로 `run.sh`가 다시 띄움.** `sleep`이 막혀 있어 python `time.sleep` 사용. 불러오기 시험은 `SAVE05=1`(배포 저장 FLAG05를 시험 저장 폴더에 복사).
- 첫 선택지까지 가는 길: 타이틀 → 이어서 → 6번 칸(배포 저장) → 방 메뉴 "방에서 복도로 나가자" → 복도 메뉴 "기숙사에서 밖으로 나간다" → 거리 지도.
- **원본(Wine) 비교는 가능함** (2026-12-01 정정: 전에 "불가"라고 적은 것은 틀림. 환경 변수를 비우지 않아 죽던 것). `tools/test/k2008/wine_orig.sh`로 원본 AI5WIN.exe를 띄워 화면을 캡처해 우리 화면과 나란히 비교한다(핵심: env -i, PulseAudio null, explorer /desktop). 모양을 추정한 곳(선택지 목록, 시스템 메뉴, 설정 화면, 건물 안 지도)은 이 방법으로 비교해 맞춘다.
- 사용자 폰 실기 검수는 아직 한 번도 안 함(전부 PC·가상 화면). 런처 등록 전에 가상 버튼·패드 기본값 설계 필요(`game-keys.sh`로 대본이 읽는 키 조사).
