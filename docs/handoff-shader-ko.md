# 인계: 쉐이더(.slangp) 기능 (2026-11-29 사용자와 합의)

다른 작업 환경(orca, 여러 AI 협업)에서 이어 갈 사람을 위한 문서다. 규칙은 `CLAUDE.md`를 따른다.
**보고·질문·커밋 설명은 모두 한국어**(사용자는 영어를 못 함, 중간 보고도 한국어).

## 1. 사용자와 정한 것
- **방식 1 = RetroArch `.slangp` 쉐이더 정식 지원.** 공개 라이브러리 **librashader**로 처리한다.
  (단순한 PNG 덧씌우기 방식은 하지 않기로 함)
- **런처**: 게임별 [설정]에 **"쉐이더 설정"** 항목. 사용자가 **.slangp 파일 자체**를 고른다(ZIP 아님).
  - 항목 밑에 **지금 설정된 쉐이더 이름**(예: `crt-royale-fast`)을 작게 표시. "끄기"도 넣는다.
  - 파일 고르기는 **안드로이드 기본 파일 창**(ACTION_OPEN_DOCUMENT)으로 고르고, 실제 경로로 바꾼다
    (게임 폴더 고를 때 쓰는 `content://.../primary:...` → `/storage/emulated/0/...` 변환과 같은 방식,
    `LauncherActivity`의 폴더 경로 변환 코드 참고). 경로로 못 바꾸는 곳(다운로드 목록·구글 드라이브 등)에서
    고르면 "폰 저장소 폴더에서 골라 주세요"라고 안내.
  - 이유: 우리 앱은 "모든 파일 접근" 권한이 있어 실제 경로만 있으면 librashader가 `.slangp` 안에 적힌
    `shaders/...` `.slang`·`.png`를 옆 폴더에서 직접 읽는다. 사용자는 RetroArch slang-shaders 폴더를 폰에 복사해 두고 고르면 됨.
- **성능**: 무거운 쉐이더(crt-royale 등)는 사용자가 알아서 가벼운 것을 고르면 됨 → 신경 쓰지 않는다.
- **32비트(armeabi-v7a)**: 사용자 말로 "요즘 쓰는 사람 없음, 신경 쓰지 마" → **arm64-v8a만 쉐이더 지원**.
  32비트·x86_64(에뮬레이터 시험용) 빌드에서는 쉐이더 메뉴를 숨기거나 "지원 안 함"으로 표시하면 됨.
- 사용자가 보낸 예제: `crt-royale-fast.slangp`(8단계, `shaders/crt-royale/src-fast/*.slang` + 마스크 PNG 3개를 부름).
  이 파일 하나만으로는 안 되고 부르는 폴더가 함께 있어야 함.
- 예상 작업량(사용자에게 말한 것): 실제 작업 1~2일 (Rust 빌드 반나절, 엔진 연결 반나절~1일, 런처 2~3시간, 확인 반나절).

## 2. 참고할 것: KairoDos (이미 안드로이드에서 librashader를 쓰는 앱)
- 공개 저장소 `makamaka456/KairoDos`(원본 MrJackSpade/KairoDos), 쉐이더 부분은 하위 저장소 `shared` = `MrJackSpade/Kairo`
  - 받기: `git clone --depth 1 https://github.com/makamaka456/kairodos && cd kairodos && git submodule update --init --depth 1 shared`
- 볼 파일 (코드는 **복사하지 말고 방식만 참고해 우리 소스로 다시 작성**, CLAUDE.md 규칙)
  - `shared/third_party/librashader/` : librashader 0.11.0 소스(+ `cargo-crates/` 오프라인용 부품 묶음), C 헤더 `include/librashader.h`, `librashader_ld.h`
  - `shared/frontend/build.gradle.kts` 45~80행: 안드로이드용 빌드 명령
    `cargo build --release --locked -p librashader-capi --target aarch64-linux-android --no-default-features --features runtime-opengl`
    환경 변수: `CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER`=NDK의 `aarch64-linux-android26-clang`, `CC_/CXX_/AR_aarch64_linux_android`
    결과 `liblibrashader_capi.so`를 jniLibs(arm64-v8a)에 넣음
  - `shared/frontend/src/main/cpp/kairo/slang_filter.h` (183줄): `libra_preset_create(경로)` → `libra_gl_filter_chain_create` → 매 프레임 `libra_gl_filter_chain_frame(원본 텍스처 → 출력 텍스처)` → 화면에 blit. GLES3 사용
  - `shared/frontend/src/main/cpp/kairo/slang_surface_presenter.h` (164줄): 소프트웨어로 그린 화면(위→아래 줄)을 GL 텍스처에 올릴 때 **위아래 뒤집기**, EGL 문맥 잃었을 때 다시 만들기
  - `shared/frontend/src/main/java/.../ShaderOptions.kt`: ZIP 받아 앱 안에 풀고 경로를 고르는 UI (우리는 ZIP 대신 파일 직접 → 이 부분은 다르게)
- 라이선스: librashader 폴더에 `LICENSE.md`(MPL-2.0)와 `LICENSE-GPL.md`가 있음(둘 중 선택으로 보임). 우리 엔진은
  "GPL-2.0 또는 그 이후"라 **MPL-2.0 쪽으로 쓰면 됨**. 앱의 라이선스 안내(있다면)에 librashader 고지 추가.

## 3. 우리 엔진에서 손댈 곳 (2026-11-29 코드 확인)
- 화면 그리기: `src/gfx.c`
  - 창·렌더러 만들기 383~395행: `SDL_CreateWindow` → `SDL_CreateRenderer(gfx.window, -1, 0)` (안드로이드는 SDL의 GLES2 렌더러)
  - 매 프레임 `gfx_update()` 539~571행: 게임 화면 + 덮개(대사창·메뉴 등 `gfx.overlay`)를 `gfx.display`(소프트웨어 그림)에 합친 뒤
    `SDL_UpdateTexture(gfx.texture)` → `SDL_RenderCopy` → `gfx_draw_virtual_cursor()` → `SDL_RenderPresent`
  - 즉 **쉐이더 입력 = `gfx.display` 한 장**(덮개까지 합쳐진 최종 게임 화면). 가상 버튼은 안드로이드 뷰라 영향 없음.
  - **주의: `SDL_RenderPresent`를 부르는 곳이 여러 군데**: `gfx.c` 569·618·629·655·665·685행(페이드 등 효과),
    `aishimai.c:997`, `doukyuusei.c:1244·1276`, `hanahebi.c:4500`(오프닝 영상). 쉐이더를 켜면 이 모두가 같은 경로를 타야 하므로
    `gfx_present()` 같은 함수 하나로 모으는 것을 추천.
  - 화면 비율(`AI5_STRETCH`), 배경화면(`gfx_draw_background`, `AI5_BACKGROUND`), 화면 흔들기(`gfx_display_offset_x/y`),
    자체 커서(`gfx_draw_virtual_cursor`)도 쉐이더 켰을 때 계속 동작해야 함.
- 제안 구조
  1. 엔진 환경 변수 `AI5_SHADER`(=.slangp 실제 경로, 비면 끔). 다른 설정처럼 런처 `GameActivity.getArguments()`에서 `nativeSetenv`.
  2. 쉐이더가 켜지면 창을 `SDL_WINDOW_OPENGL` + GLES 3.0 문맥(`SDL_GL_SetAttribute` 메이저 3)으로 만들고,
     SDL 렌더러 대신(또는 렌더러와 같은 문맥에서) `gfx.display`를 GL 텍스처에 올려 librashader로 그린 뒤 `SDL_GL_SwapWindow`.
     SDL 렌더러와 GL을 섞는 방법도 있지만(`SDL_RenderFlush` 후 직접 GL 호출) 상태가 꼬이기 쉬움 → 쉐이더 켰을 때만 GL 직접 경로를 권장.
  3. librashader는 `librashader_ld.h`로 실행 중에 불러오면(dlopen) 파일이 없는 빌드(32비트·PC)에서도 엔진이 그대로 돎.
     못 불러오거나 쉐이더 읽기 실패 → 쉐이더 없이 실행 + 오류 내용을 화면/로그로 알림.
  4. 앱을 내렸다 올리면(안드로이드) GL 문맥이 사라질 수 있음 → 필터 체인 다시 만들기(KairoDos presenter 참고).
- 런처(`android/app/src/main/java/org/ai5sdl2/launcher/`)
  - `LauncherActivity.gameSettings()`: 지금 맨 위 두 줄이 "게임 폴더 변경"·"게임 실행 파일 변경"(`which0 == 0/1`), 그 뒤 `which = which0 - 2`로 나머지.
    "쉐이더 설정"을 넣을 때 번호 계산 주의. 설정 값은 게임별 키 `g.<게임>.shader`(`AppSettings.gk(id, "shader")`) 추천.
  - 목록 줄 아래 작은 글씨(`gameRow`의 `t2`)나 설정 항목 글자에 쉐이더 이름(파일 이름에서 `.slangp` 뺀 것) 표시.
  - 게임 중 ⚙ 메뉴(`GameActivity`)에서도 바꿀 수 있으면 좋음(필수 아님).
- 빌드(`.github/workflows/android.yaml`, `android/app/build.gradle`)
  - 지금 ABI: `arm64-v8a`, `armeabi-v7a`, `x86_64`(x86_64는 CI 에뮬레이터 실행 시험용). librashader는 arm64만 빌드하면 됨.
  - CI에 Rust 설치(`dtolnay/rust-toolchain` 등) + `rustup target add aarch64-linux-android`, NDK clang을 링커로 지정.
    빌드가 10분 넘게 걸릴 수 있으니 `actions/cache`로 `target/`(또는 결과 .so) 캐시 (FFmpeg 캐시처럼, `android.yaml` 52~58행 참고).
  - librashader 소스는 저장소에 넣지 말고 CI에서 받기(태그 고정, 예: librashader `librashader-v0.11.0` 또는 crates.io `librashader-capi` 0.11.0 —
    정확한 버전 이름은 확인 필요).
- PC 시험: 작업 공간 리눅스에서도 librashader(OpenGL 런타임)를 빌드해 Xvfb + Mesa(소프트웨어 GL)로 스크린샷 확인 가능
  (`tools/test/setup.sh`, 게임 창은 Xvfb 1280x960의 (320,240)에 640x480). 쉐이더 켬/끔 스크린샷 비교를 사용자에게 보여 줄 것.
  slang-shaders 예제는 `https://github.com/libretro/slang-shaders`에서 받음(공개 저장소에 넣지 말 것 — 라이선스가 쉐이더마다 다름).

## 4. 확인 기준 (끝났다고 말하려면)
- PC: crt-royale-fast(또는 가벼운 crt-easymode·scanline) 켰을 때와 껐을 때 스크린샷. 꽃과뱀·YU-NO 한 장면씩.
- 페이드·화면 흔들기·오프닝 영상(꽃과뱀)·4:3/16:9·배경화면이 쉐이더 켠 상태에서도 나오는지.
- 쉐이더 파일이 깨졌거나 없는 경우 게임이 멈추지 않고 쉐이더 없이 실행되는지.
- APK(arm64) 빌드 성공 → 사용자 폰 확인(사람 몫). 릴리즈 방법은 스킬 `launcher-release` / `CLAUDE.md` "정식 릴리즈".

## 5. 지금까지 상태 요약 (2026-11-29)
- 최신 정식 릴리즈 **v1.1**(versionCode 11): https://github.com/makamaka456/ai5-sdl2/releases/tag/v1.1
  - [설정]에 게임 폴더 변경·실행 파일 변경, 목록 길게 누르기 메뉴 삭제, YU-NO 음성판(AI5WIN_VOICE.exe) 기본·전용 가상 버튼
  - YU-NO 음성: PC에서 소리를 파일로 녹음해 확인(음성판에 VOICE_A/6879.ogg가 일치도 0.85로 들어 있음, 일반판 0.02). 폰 확인 대기
- 나머지 남은 일: `CLAUDE.md` 끝 "2026-11-28 작업"·"2026-11-29 작업", `docs/handoff-hanahebi-ko.md` 8장(꽃과뱀 상태 화면 원본 그림, 다른 층 방 클릭 이동),
  `docs/analysis-nonomura-dk4-ko.md`(노노무라·드래곤나이트4 대략 분석), 비욘드·샹그릴라 목록 정리(미결정)
- 작업 공간 주의: 이 클라우드 작업 공간에서는 Wine이 바로 꺼짐(2026-11-28 확인) → 원본 화면 비교 불가.
