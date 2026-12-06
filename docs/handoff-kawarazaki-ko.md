# 하원기가의 일족(河原崎家の一族, 2003 멀티팩판) 포팅 인계

게임 파일: 비공개 저장소 릴리즈 `하원기가`(Kawasaki.zip 661MB, 설명서 PDF 2개). 작업 공간 `/home/user/gamedata/kawarazaki`(IE·DirectX 설치 폴더·Install/UnInst는 뺌). 설명서·공략: 한글 PDF가 일본 공략을 번역한 것(엔딩 19개, 18번은 A/B 분기, 로쿠로 사망 배드 엔딩이 대부분).

## 1~3단계 결과 (2026-12-06, 사람 확인 전)
### 엔진 계열 (중요한 정정)
- 처음에는 AI5WIN.exe와 다른 새 엔진이라고 짐작했으나 **틀렸다**. libai5에 이미 `GAME_KAWARAZAKIKE`(2003-10-24, "AIWIN engine")가 있고 `game_is_aiwin()`이 참(취작·취작 DVD와 같은 계열). 대본 해석표 `kawarazakike_tables`, 시스템 함수 `mes_sys_kawarazakike = mes_sys_shuusaku`(취작과 같음), 대본 파서 `parse_aiw.c`에 KAWARAZAKIKE 분기가 이미 있음.
- 단, 이 저장소의 **엔진 쪽(`src/`)에는 카와라자키 모듈이 없음**: `--game=kawarazakike` → `Game "kawarazakike" not supported`. 취작 모듈(`src/shuusaku/`, 약 4000줄)이 같은 AIWIN 계열이라 본보기.
- 노노무라(`AI5WIN.exe`, 대본 형식 다름)와는 다른 엔진. 겉모양(설치 폴더·id.ini·data/·html/)만 같은 세트.
- 사용자가 준 설명 글에 "kawaxp-switch-runtime" 등 이 저장소에서 확인 못 한 이름이 있음 → 근거 없으면 쓰지 말 것.

### 파일 형식 (probe 프로그램으로 확인: `tools/re/kawarazaki_probe.c`, libai5.a + libnulib + -lpng -lz 로 컴파일)
- `mes.ARC`(90), `gcc.ARC`(349), `sequence.ARC`(133: `.ax` 117·`.msk` 16), `voice.ARC`(ogg 2170): 앞 u32 개수 + 항목당 40바이트(이름 32 + 위치 u32 + 크기 u32), 항목 암호 없음.
  - **mes.ARC·voice.ARC·sequence.ARC는 압축 안 됨**(libai5 기본은 AIWIN이면 LZSS 비트 압축 해제를 시도해 실패 → `ARCHIVE_RAW`로 열어야 함). gcc.ARC는 ARCHIVE_RAW로 열고 `cg_load_arcdata`가 해독(349/349 성공, 경고 4건 "alpha height/width is too small"은 한글패치 그림만 해당, 원본에는 없음).
  - 대본 90/90개 `mes_parse_statements` 성공(오류 0).
- `bgm.AWF`(16)·`effect.AWF`(249)·`effect2.AWF`(69)·`effect3.AWF`(11): libai5 AWF 형식(항목 52바이트 = 이름 32 + 위치·크기·반복 시작·끝·…), 안에 RIFF WAV, 반복 구간 있음 → 전부 읽힘. `SE*.WAV`·`DEAD.WAV` 등.
- 설정 `AI.INI`([SOUND] VOL…/MUTE…/AWF…, [MESSAGE], [SYSTEM] MESARCDATA/SEQARCDATA/GCCARCDATA 등), 저장 `savedata/FLAG0000~`(4336바이트, 100개쯤), `SkipFlag`, `SaveData0000`. 이미지 이름: `sl_save.gcc`·`sl_load.gcc`·`backlog.gcc`·`cg_bg1.gcc`·`spg01~19.gcc`·`bktitlen.gcc`·`endk.gcc`.
- AI.exe 문자열: `SpriteMes`·`SpriteHisMes`·`SpriteSel0~3`·`SpriteSelectUp/Down`(대사창·지난 대사·선택지 스프라이트), `Sequence Area`, `ARCDECODE`, `ending.mes`, `startup.mes`(ARC 목록에는 STARTUP.MES·TERM.MES·SCENE.MES·SOUND.MES 이름이 있으나 파일 이름 대소문자 때문에 내 probe가 못 찾은 것으로 보임 — 확인 필요).

### 한글패치 (3단계)
- 파일이 같은 폴더에 **덮어쓴 상태**, 원본은 `_backup_orig/`(AI.exe·gcc.ARC·mes.ARC)에 남아 있음. 표시 파일 없음 → 취작(`AIWINK.INI`)처럼 INI 이름으로 못 알아냄 → 대본 글자 통계(CP949 0xB0~0xC8 대 SJIS 0x82·0x83)로 감지(꽃과뱀·동급생1과 같은 방식). 패치 대본에서 CP949 글자쌍 242682, 원본 일본어 가나쌍 180415로 구분 확실.
- 대본 82/90, 그림 30/349(menu·title_pt·sl_*·setting·end_staff01~11·cg_*·soundk_* 등)가 바뀜. 대본 인코딩 = CP949, 그림 크기는 원본과 같음(menu.gcc 한국어 버튼, title_pt.gcc 한국어 메뉴 스크린샷 확인).
- AI.exe 패치 82곳: 글꼴 문자 집합 `0x80(SHIFTJIS)→0x81(HANGUL)` 6곳, 문자열 크기 `84 03→bc 02`, 함수 2개를 `return 1`로 바꿈(0x2c9a0·0x2d0e0, 일본어 환경 검사로 추정 — 미확인), 오류 메시지 한국어화. 엔진에서는 CP949 + `NanumGothic.ttf`로 같은 효과(이 저장소의 한글판 모드).

## 앞으로의 계획 (정정판 — AIWIN 계열이라 단계가 줄어듦)
1~3 완료. 4 EXE 분석(취작과 다른 점만: 시스템 함수 번호·변수·그림 처리, Opus 높음, 범위 좁힘) → 5 엔진 모듈 `src/kawarazaki.c` 등록·PC 타이틀 실행 → 6 그림·전환·대사창·선택지(SpriteMes/Sel) → 7 소리(AWF·ogg 음성, 반복) → 8 저장/불러오기(원본 FLAG 호환)·지난 대사·설정·타이틀 메뉴 → 9 연출 `.ax/.msk`·감상 모드(CG·장면·음악·엔딩) → 10 대본 90개 전수 자동 시험 → 11 공략대로 엔딩 19종 → 12 Wine 원본 비교 → 13 런처 등록·버튼·패드 → 14 릴리즈 → 15 폰 확인.
