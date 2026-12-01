---
name: launcher-release
description: 안드로이드 런처 APK를 빌드하거나 정식 릴리즈(v0.6 등)를 만들 때 쓴다. 사용자가 "APK 만들어", "릴리즈 하자", "버전 올려"라고 할 때만. 작업 공간에서는 태그 푸시가 막혀 있어 Actions 손 실행으로 태그·릴리즈를 만든다.
---

# APK 빌드·정식 릴리즈

- APK는 GitHub Actions `Android` 워크플로(`.github/workflows/android.yaml`)가 만든다(작업 공간은 dl.google.com이 막혀 직접 빌드 불가).
  평소 커밋은 `[skip ci]`로 빌드를 막아 둔다.

## APK만 (시험판)
`[skip ci]` 없이 커밋·푸시 → 브랜치 빌드(약 5분, 에뮬레이터 실행 시험 포함) → `android-latest` 사전 출시에 `ai5-launcher.apk`.
확인: `gh api "repos/makamaka456/ai5-sdl2/actions/workflows/android.yaml/runs?branch=claude/lucid-tesla-qpa0cp&per_page=1" --jq '.workflow_runs[0]|[.id,.status,.conclusion,.head_sha[0:7]]|@tsv'` → 성공이면 https://github.com/makamaka456/ai5-sdl2/releases/tag/android-latest

## 정식 릴리즈
1. `android/app/build.gradle`의 `versionCode`(+1 이상)·`versionName` 올리기, `android/release-notes.md`(한국어 설명: 되는 것·고친 것·알려진 문제) 고치기.
2. `[skip ci]` 없이 커밋·푸시 → 브랜치 빌드가 끝날 때까지 기다림(같은 브랜치 실행끼리는 나중 것이 앞 것을 취소).
3. 정식 릴리즈 실행: `gh api -X POST repos/makamaka456/ai5-sdl2/actions/workflows/android.yaml/dispatches -f ref=claude/lucid-tesla-qpa0cp -f 'inputs[release_tag]=v1.3.5'` (GitHub MCP 도구는 없어짐, GraphQL을 쓰는 `gh release`·`gh pr` 등은 막혀 있고 `gh api` REST만 됨).
4. 약 6분 뒤 `gh api repos/makamaka456/ai5-sdl2/releases/tags/<태그> --jq '{url:.html_url,apk:[.assets[].browser_download_url]}'`로 정식 릴리즈·`ai5-launcher.apk` 첨부 확인(`releases/latest`가 그 태그인지도) → 사용자에게 릴리즈 주소와 APK 주소를 알림.
- 서명 키 `android/ai5-launcher.keystore`는 고정(바꾸면 사용자가 지우고 다시 설치해야 함).
- 첫 정식판: v0.5 (2026-11-17).
- **기다리기**: `sleep`은 막혀 있다 → Monitor로 `until gh api ... | grep -q .; do sleep 20; done`(30분 안). 브랜치 빌드 성공 확인 → 정식 릴리즈 실행 → 릴리즈 첨부 확인 순서.
- **버전 번호**: 0.5(2026-11-17) → 1.0 → 1.1 → 1.2(노노무라) → 1.3(동급생1 한글판 자동 감지) → 1.3.5(패드 우클릭·⚙ 동작). 작은 기능 수정은 1.3.5처럼 세 자리로. `versionCode`는 항상 +1(1.3.5 = 14).
- **자바 코드는 PC에서 컴파일 못 한다**: 브랜치 빌드가 컴파일 확인이므로, 자바를 고쳤으면 정식 릴리즈 전에 브랜치 빌드 성공부터 본다.
- 릴리즈 노트(`android/release-notes.md`): "바뀐 것 / 검수 내용(PC, 폰 확인 전) / 알려진 문제"를 정직하게. 폰에서 확인 안 한 것은 그대로 적는다.
