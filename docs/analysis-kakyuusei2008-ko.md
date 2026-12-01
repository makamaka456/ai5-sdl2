# 하급생 (2008 윈도우판, 한글패치) 분석 — H1-1·H1-2 (2026-12-01)

게임 파일(비공개): `/home/user/gamedata/kakyuusei2` (릴리즈 `Kakyuusei`의 kakyuusei.zip). 이 문서에는 게임 내용 없이 숫자·형식만 적는다.

## H1-1 파일 목록
| 파일 | 개수 | 내용 | 압축 |
|---|---|---|---|
| mes.arc | 1016 | 대본(.MES) + LIBLARY.LIB | 없음(INI MesType=0) |
| data.arc | 867 | AX 630·DAT 100·PAL 100·A6 12·CCD/EVE/MPC 각 8(던전·마을 지도 FLOOR1~5, GROUND, MACHI)·DEFMAIN.MES | 없음(DataType=0) |
| mmo.arc | 1727 | 그림 .MMO (압축 해제 뒤 768,002바이트 안팎, 형식 미해독) | 있음(BgType=1) |
| bgm.arc | 52 | WAV | |
| se.arc | 87 | WAV | |
| tina1/2.arc | 967/959 | OGG (INI [Voice] TINA) | |
| voice.arc | 15438 | OGG | |
- 아카이브 암호: 일반 AI5WIN(이름 칸 0x100바이트, 이름 키 0x72, **크기·오프셋 칸이 뒤바뀐 순서**) — libai5 detect가 이미 풂.
- 이전 2008판과 다른 파일: mes.arc(+59바이트), AI5WIN.exe, INI. 나머지 7개 아카이브는 동일.
- INI: StartMes=start.mes, MesType=0, DataType=0, BgType=1, 화면 `ELFIMAGE\*.Arc` 경로, [Voice] TINA, [START] IsFirst, [MAP] IsCanselAutoMove.
- 주의: libai5 `arcdump`는 기본 LZSS 해제를 하므로 mes/data는 RAW(플래그 2)로 열어야 함(`/tmp/re/arcall ARC OUT 1`). 안 그러면 0이 많은 깨진 파일이 나옴.

## H1-2 대본
- 형식: 노노무라·꽃과뱀과 같은 계열(첫 u32 = 주소표 크기, `defproc`, `var4`, `System.function[n]`). `mesdis nonomura`로 1016개 전부 오류 없이 풀림(실패 0).
- 모르는 명령(OP_): 0x17(133,460회), 0x1B(20,107회), 0x1F(401,158회) — 노노무라의 0x17 n(저장 지점)과 같은 번호일 수 있으나 빈도가 훨씬 높아 **뜻 미확인**(H1-3에서 EXE로 확인).
- System.function 사용 번호(횟수): 0:2 1:63 2:1387 3:26752 4:24 5:932 6:191 7:26070 8:2609 9:7672 10:17 11:11316 12:1014 13:2 14:80272 15:24 18:14 19:133454 24:673 26:6 27:4 29:2 (노노무라 표 0~22번 구현 범위 안. 26·29는 새로 확인)
- Util 첫 인자: 0:23 1:3534 2:17 5:16 6:2832 10:2 12:1 16:1 17:1 94:8 111:1 127:136 129:3 130:4 133:3 138:1 141:2 142:1 200:1 201:1 202:2 1000:1 1100:13 1200:2 1210:1 1300:3 — 노노무라에 없는 것: 94·127·129·130·133·138·141·142·1100·1200·1210·1300 (127은 `Util(127,0,0,988,588,n)`처럼 큰 좌표를 쓰니 화면 크기 확인 필요)
- LIBLARY.LIB: defproc 30개, 8373줄.
- 대본 이름: SCENE* 365, A~L 시리즈 각 26~30, EVENT* 약 100, FLOOR* 10 등. 호출: `call_sub(0)` 133k회 등.

## H1-3 EXE 정찰 (Ghidra 11.2.1, 2026-12-01)
- AI5WIN.exe 2008-07-18 빌드, 패킹 없음, MSVC C++(클래스·RTTI 이름 남아 있음). 노노무라와 같은 계열 엔진의 후속판.
- 디컴파일 결과는 작업 공간 `/tmp/kg/K08.decompiled.c`(게임 코드라 공개 저장소에 안 넣음, 다시 만들기: `analyzeHeadless /tmp/kg/proj K08 -import AI5WIN.exe -postScript DecompileAll.java 출력.c`, 약 15분).
- **문장 분기** `FUN_00418180`(표 0x41845c, 0~0x1f), 실행 객체 가상함수표 0x47e074.
  - 0x17 n (0x419f60): 지금 대본 이름 보관 + n을 메모리 +0x2174(저장 지점 번호)에 + 0x43a5b0 → **노노무라의 저장 지점과 같음**
  - 0x18 식 (0x41a0a0): 대본 머리 주소표[n]으로 점프 → 노노무라와 같음
  - 0x1B(인자) (0x41a220): 인자 n번 목록(+0x4bc14+n×16)을 비움(어떤 목록인지는 P 단계에서 확인. 대본 첫머리 0x1B(1)~(17))
  - 0x1F n (0x41a570): 4바이트 읽고 버림 → 노노무라 `vm_stmt_skip_dword`와 같음
- **System 분기** `FUN_00428120`(표 0x4284d0, 0~0x1d): 노노무라 `FUN_004216a0`과 같은 구조. 0 글꼴 크기, 1 숫자, 2 커서(0x428d50: 0 보이기 1 숨기기 2 위치 읽기 3 … 5 휠), 3 0x428f50, 4 0x429370, 5 0x4299e0, 6 0x429d70, 7 0x42a000, 8 0x42a4b0, 9 0x42a640, 10 0x42a860, 11 0x42aba0, 12 0x42b040, 13 색, 15 0x42b330, 16 0x42b390, 18 0x42b4c0, 19 0x42b530, 20 0x42b850, 22 0x42b930, 24 0x42be60, 25 0x42c1c0, 26 0x42c550 (뜻 확정은 P 단계에서 노노무라 구현과 하나씩 대조)
- **Util 분기** `FUN_004144e0`: 0~0x11(작은 기능), 1000 타이틀(CTitle: LOGOBKC.mmo·menu.mmo), 1001 이름 입력(CName, name.mmo), 4 보통 선택지(CNormalSelect), 5 배경 선택지(CBGSelect), 111 달력(CCalendar, 4gatu~3gatu.mmo), 127 0x416790, 138 스태프 롤(CStaffRoll), 141·142 0x42da50, 1100 0x4162e0/0x416540, 1200 저장 칸(CSlot), 1210 여자아이 목록(CGirls), 1300 0x417aa0. **94·133은 분기에 없음**(원본도 무시로 추정).
- 원본 EXE 안에 만들어진 화면(클래스): CTitle, CName/CInputName, CNormalSelect, CBGSelect, CAdvSelect, CItemSelect, CCalendar, CSlot, CGirls, CStaffRoll, CDialog, CPopUpMenu, CMesWnd, CConfig, CJetCorstar(제트코스터?), CSpriteDays·CSpriteTimeMoney·CSpriteFaceMes(날짜·시간·돈·얼굴 표시), CAnimeManager → **꽃과뱀처럼 이 화면들을 우리가 다시 만들어야 함**(포팅 분량의 대부분).

## H2-1 .MMO 그림 형식 (확인: 배경 2장·얼굴 시트 1장 PNG로 눈 확인)
- 아카이브 수준 압축 없음(RAW로 꺼냄). 파일 = 헤더 0x28바이트 + 색 데이터(LZSS, libai5 `lzss_decompress` 그대로) [+ 알파].
- 헤더: "MMO " / u32 0 / u32 0 / u32 가로 / u32 세로 / u32×4 사각형(0,0,가로,세로) / u32 0x24 = 색 데이터 압축 크기(0이면 알파 없음, 0이 아니면 그 뒤에 알파가 있는 것으로 추정 — DIALOG00~04 등 9장).
- 색 데이터: BGR 24비트, **아래 줄부터** 저장. 첫 줄은 "왼쪽 화소 + 차이", 나머지 줄은 "위 줄 화소 + 차이"(바이트별 mod 256). 원본 해독 함수 0x432bb0, LZSS 0x432a30.
- 크기 분포: 640×400 1180장(배경), 88×88 17, 480×1000 15, … 인물 얼굴 시트는 초록(0x00FF00) 바탕 → 투명색으로 추정.
