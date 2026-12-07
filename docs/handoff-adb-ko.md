# 인계: 폰(adb)으로 직접 확인·수정하는 방 (2026-12-07)

이 문서는 **사용자 PC에서 adb로 안드로이드 기기를 조종할 수 있는 Claude 세션**이 이어서 일하기 위한 것이다.
클라우드 작업 공간은 폰에 닿지 않아서, 폰에서만 나는 버그는 이 방에서 재현 → 원인 확정 → 수정한다.

먼저 읽을 것: 저장소 루트 `CLAUDE.md`(작업 규칙: 한국어 보고, 4줄 보고, 눈으로 확인 전 "됐다" 금지, 게임 파일 커밋 금지, 릴리즈는 사용자 허락 후).
하급생(2008) 자세한 내용: `docs/handoff-kakyuusei2008-ko.md`.

## 저장소·브랜치·빌드
- 저장소 `makamaka456/ai5-sdl2`, 작업 브랜치 **`claude/lucid-tesla-qpa0cp`**(여기에 커밋·푸시). 서브모듈 `subprojects/libai5`(같은 이름 브랜치).
- **APK는 GitHub Actions가 만든다**: 브랜치에 푸시(커밋 메시지에 `[skip ci]` 없이) → 약 5분 → 사전 출시 `android-latest`에 `ai5-launcher.apk`.
  - 받기: https://github.com/makamaka456/ai5-sdl2/releases/download/android-latest/ai5-launcher.apk
  - 설치: `adb install -r ai5-launcher.apk` (서명 키 고정이라 덮어 설치됨)
  - PC에 Android SDK/NDK가 있으면 `android/`(Gradle)로 직접 빌드해도 됨. 없으면 위 방식.
- 정식 릴리즈(사용자가 허락할 때만): 스킬 `.claude/skills/launcher-release/SKILL.md`. 마지막 정식판 **v1.6.1**(versionCode 18). 다음은 v1.6.2.
- PC(리눅스) 엔진 빌드·시험 방법은 `CLAUDE.md` "PC 빌드". 윈도우 PC에서는 굳이 안 해도 됨(폰 확인이 목적).

## 폰 조작 기본 (adb)
```
adb devices
adb shell pm list packages | findstr ai5          # 패키지 이름 확인
adb shell wm size                                  # 화면 해상도(탭 좌표 기준)
adb exec-out screencap -p > shot.png               # 화면 찍기
adb shell input tap X Y                            # 누르기
adb shell input keyevent 4                         # 뒤로가기 (KEYCODE_BACK)
adb shell screenrecord --time-limit 20 /sdcard/rec.mp4 && adb pull /sdcard/rec.mp4
adb logcat -c ; adb logcat -v time > logcat.txt    # 엔진 기록(SDL/엔진 WARNING·ERROR가 나옴)
```
- 게임은 별도 프로세스(`:game`)에서 돈다. 엔진 기록은 logcat의 SDL 태그.
- 게임 폴더(폰)는 사용자가 지정한 폴더, 저장은 그 안 `launcher-save/`.
- 엔진 시험 스위치는 환경 변수라 폰에서는 바로 못 씀. 필요하면 `GameActivity.getArguments()`에서 `nativeSetenv(...)`로 임시로 넣어 빌드(커밋 전 제거).

## 해결할 문제 (우선순위 순)

### 1. 하급생(2008) 첫 등교 자기소개 중 멈춤 (사용자 신고, 폰에서만)
- 증상: 교실에서 여자아이들이 차례로 자기소개(대본 `27C_EV.MES`가 `n_pic/n_talk → e_ → f_ → q_ → a_ → i_` 순서로 부름, 끝나면 `GIVEME.MES` → `floor5.mes` 학교 지도) 중 **간헐적으로 대사가 멈추고 빈 대화창 + 여자 캐릭터 눈만 깜빡이며 진행 불가**. 넘기기 버튼(Ctrl 누름)으로 진행할 때도, 직접 탭으로 넘길 때도 났음.
- 클라우드 PC 시험(소리 없음, 자동 클릭 0.35/0.7/1.2초 간격, 새 게임부터 3번): **재현 안 됨**. 세 번 모두 여섯 명 소개를 지나 지도까지 감.
- PC와 폰의 차이(용의자):
  - 폰은 실제 음성·효과음(SDL_mixer 경로 `src/audio_sdl_mixer.c`, PC 시험은 가짜 소리). 음성은 대사 대기 시작 때 `System[7](3)`으로 재생(`kakyuusei2008.c k8_voice_play_pending`, `nonomura.c` 1395 부근), 자동 진행은 음성이 끝날 때까지 대기(`kakyuusei2008_mesw.c` 600 부근 `audio_is_playing(AUDIO_CH_VOICE0)`).
  - LIBLARY 서브 10·17은 `System[6](3,ch)`(효과음 재생 중?)이 0이 되거나 키 7(Ctrl)/0(결정)이 눌릴 때까지 도는 대기 루프. 효과음 상태가 계속 "재생 중"이면 Ctrl·결정 입력으로만 빠짐.
  - 터치 입력: 탭 = 손 뗄 때 왼쪽 클릭 80ms(`src/input.c`). 짧은 눌림이 대기 루프의 입력 확인과 어긋날 가능성.
  - 눈 깜빡임 = `.ax` 애니메이션(`System[3]`, 예: `n.ax`)이 계속 돌고 대본만 무언가를 기다리는 상태.
- 할 일: 폰에서 재현 → 멈춘 순간 logcat·스크린샷 → 어느 명령에서 멈췄는지 확정. 필요하면 임시 로그를 엔진에 넣어(예: 대기 루프 진입/탈출, `System[6](3)`·`System[7](4)` 결과) 빌드해서 다시 재현.

### 2. 하급생(2008) 캐릭터 깜빡임 (사용자 신고)
- 증상: 대화가 끝나 캐릭터가 페이드아웃된 뒤, 다음 캐릭터가 나오기 전에 **이전 캐릭터가 잠깐 페이드인했다가 다시 페이드아웃**.
- 클라우드 PC 녹화(25fps, 1회)에서는 못 봄(확정 아님).
- 용의자: 화면 표시 `System[10]`(`src/nonomura.c nonomura_present`, 하급생도 같은 코드). 모드 0·1은 표시 후 **직전 화면(PREV)을 뒤 버퍼(BACK)로 되돌려 씀** — 꽃과뱀 원본에서 확인한 동작을 노노무라·하급생에도 그대로 씀. 하급생 EXE에서 같은지 **확인 안 함**. 캐릭터 표시·제거는 LIBLARY 서브 21·22·28(`[10](1)`, `[24](1,7)`, `[3](7)`·`[3](8)`).
  - 서브 28(arg 0) = `[3](7)` 후 var4[4000]==1이면 `[10](1)` 크로스페이드, `[24](1,7)`.
  - 서브 21 = 1번 화면(배경)을 복사하고 `[3](8)`, var4[4000]==0이면 `[10](1)`.
- 할 일: 폰에서 `screenrecord`로 캐릭터 교체 구간을 녹화해 몇 프레임에 걸쳐 나오는지 확인 → 원본(하급생 2008 `AI5WIN.exe`) `System[10]` 처리와 비교. 원본 확인 없이 추측으로 고치지 말 것.

### 3. 가상 버튼이 안 그려짐 (사용자 신고, 수정했지만 폰 확인 전)
- 증상: 가상 버튼 편집(위치 설정)에 들어가면 오른쪽 버튼이 안 보이고, 편집을 끝내면 모든 버튼이 안 보임. **홈 화면에 나갔다 돌아오거나 앱을 다시 켜면 정상**.
- 조치(06b29ea): 대화상자가 닫혀 포커스가 돌아올 때·편집 시작/끝에 오버레이를 맨 위로 다시 쌓고 버튼을 다시 그림(`ButtonLayer.refresh()`, `GameActivity.onWindowFocusChanged`). 편집 패널이 버튼을 가리지 않게 아래/위로 옮김(`movePanel`), 버튼마다 크기를 알면 스스로 배치(`placeOne`), 끌기 좌표 보정.
- 할 일: 최신 APK로 폰에서 확인. 아직 나면 원인 확정(SDL SurfaceView가 오버레이를 덮는지 등).

### 4. 같이 들어간 것 (폰 확인 전)
- ⚙ 가상 버튼도 "표시할 버튼"에서 끌 수 있음. 안드로이드 **뒤로가기 키 맵핑**(키맵핑 화면 "안드로이드 뒤로가기 키", 기본 = 런처 설정 열기), **뒤로가기 길게 누르기 = 항상 런처 설정**(`AppSettings.backValue/backChoices`, `GameActivity.dispatchKeyEvent`).
- "회상·감상 처음부터 열기"(`AI5_OPEN_ALL`): 7개 게임 추가(`src/openall.c` + `src/shuusaku/view.c`, 조사 기록 `docs/openall-survey-ko.md`). 하원기가·노노무라는 값이 없으면 열림으로 통일(1594c74). 동급생1 인물별 추억 화면(`*_Z.MES`) 포함(9593ae5).
  - 사용자 신고: 하원기가 CG 감상에서 옵션을 켰는데 첫 칸만 보임 → PC에서 **옵션을 끈 상태와 똑같은 화면**. 폰에서 옵션 값이 엔진에 안 넘어간 것으로 보임. 폰에서 ⚙ 설정 목록의 "회상·감상 처음부터 열기" 상태를 확인하고, logcat이나 임시 로그로 엔진이 받은 `AI5_OPEN_ALL` 값을 확인할 것(`GameActivity.applyDisplaySettings`).

## 코드 위치 요약
| 무엇 | 파일 |
|---|---|
| 하급생(2008) 엔진 | `src/kakyuusei2008*.c` (노노무라 `src/nonomura.c` 위에 덮어씀) |
| 화면 표시 `System[10]` | `src/nonomura.c` `nonomura_present`, `crossfade_to` |
| 대사 대기·자동 진행·음성 | `src/kakyuusei2008_mesw.c` `wait_message` |
| 소리(안드로이드) | `src/audio_sdl_mixer.c` |
| 터치 입력 | `src/input.c` |
| 런처·가상 버튼 | `android/app/src/main/java/org/ai5sdl2/launcher/` (`GameActivity`, `ButtonLayer`, `AppSettings`, `LauncherActivity`) |
| 감상 열기 | `src/openall.c`, 각 게임 모듈의 `open_all()` |
| 대본 디스어셈블 | 하급생 대본은 `tools/re/mesdis.c`로 잘 안 풀림(노노무라 형식). 런타임 로그 `AI5_LOG_MES=1`(대본 이동) 활용 |

## 보고 방식
- 끝날 때마다 "한 일 / 확인 결과(스크린샷·녹화) / 남은 문제 / 다음 단계" 4줄 이내, 한국어.
- 자동 확인은 "사람 확인 전"이라고 쓴다. 고친 뒤에는 폰 화면 증거를 남긴다.
- 이 문서와 `docs/handoff-kakyuusei2008-ko.md`에 결과를 이어 적고 커밋·푸시.
