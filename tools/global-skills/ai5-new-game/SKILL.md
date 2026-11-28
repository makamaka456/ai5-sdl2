---
name: ai5-new-game
description: elf AI5WIN 엔진 게임(동급생2·유작·취작·꽃과뱀 등)을 오픈소스 엔진 ai5-sdl2(makamaka456/ai5-sdl2, libai5)에 새로 지원하거나 한글패치판을 돌릴 때의 방법. 원본 exe 분석, System/Util 함수 구현, 한글(CP949) 처리, 안드로이드 런처 추가. "새 elf 게임 지원", "AI5WIN", "ai5-sdl2" 같은 말에 쓴다.
---
# ai5-sdl2에 elf 게임 추가하기

자세한 기록은 저장소 `makamaka456/ai5-sdl2`의 `CLAUDE.md`, `docs/handoff-hanahebi-ko.md`, `tools/re/README-ko.md`. 저장소가 있으면 그것부터 읽는다.

## 판별
- 폴더에 `AI5WIN.EXE` → AI5WIN, `AI6WIN.exe` → AI6WIN(다른 엔진, 대상 아님). 같은 AI5WIN도 시기별 대본 형식이 달라 게임별 모듈(`src/<게임>.c`)과 libai5의 GAME_<이름>을 둔다.
- 기존 지원 게임 동작을 깨지 않는다: 새 코드는 그 게임 전용 파일에, 공통 코드 변경은 게임 조건으로 감싼다.

## 분석 순서
1. 묶음 파일(.ARC/.LIB/.AWD) 목록·형식 → libai5에서 열기. 깨진 항목 하나는 건너뛰기.
2. 대본(.MES)이 부르는 System[n]/Util(n) 번호를 전수 뽑아 표로(어느 대본이 몇 번 씀).
3. 원본 exe를 Ghidra 헤드리스로 디컴파일 → Util 분기 함수(switch case 번호)를 찾아 번호마다 동작을 옮김. 주소를 메모에 남김.
4. 화면이 안 맞으면 Wine 원본과 나란히 비교(game-port-qa 스킬).

## 자주 만나는 것
- 그림: G24m 투명 마스크 길이 불일치, BMP식 아래부터 줄, 초록 0x00ff00 투명.
- 화면 버퍼 번호(0 보이는 화면, 15 뒤 버퍼 등)와 표시 후 복사 규칙.
- 세이브: 원본 파일 이름·크기 그대로. 화면 기록 재생으로 불러오기 화면 복원.
- 대본 call 복귀 이름 길이 제한, 작업 메모리 오프셋(0이면 대본을 덮어씀).
- 한글패치판: 대사 CP949, 폰트 교체, `PATCH/` 폴더 우선. 자동 감지 = 대본 첫 바이트 통계. 패치가 번역 안 한 일본어 줄은 SJIS로 읽고 표로 한국어 대체. 숫자 출력은 CP949 전각.
- 그림 속 일본어 글자: 그 부분을 지우고 한국어로 다시 그림.

## 안드로이드 런처
- `android/`(Gradle, SDL2, CMake). 게임 파일은 복사하지 않고 폴더 직접 읽기. 게임별 가상 버튼·키맵(`AppSettings.GAME_BUTTONS`), 저장은 `AI5_SAVE_DIR`.
- 별도 창(SDL_CreateWindow)은 안드로이드에서 실패 → 화면 안 덮개로.
- 릴리즈: versionCode/Name 올리고 Actions `Android` 워크플로 손 실행(release_tag).

## 금지
게임 원본·한글패치·참고 APK와 거기서 꺼낸 파일은 공개 저장소에 절대 커밋하지 않는다(비공개 `elf-games-private`). 참고 APK 코드 복사 금지. GPL-2.0 유지.
