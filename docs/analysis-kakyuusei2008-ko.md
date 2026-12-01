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
