#!/bin/bash
# 원본 AI5WIN.exe를 Wine으로 돌려 화면을 비교하는 방법 (2026-12-01 확인, 이름 입력 화면까지 동작)
# 사용: wine_orig.sh <게임폴더> [창크기 기본 800x600]  → DISPLAY :6 에 뜸 (게임 엔진 시험은 :5). 캡처: DISPLAY=:6 import -window root x.png
# 핵심 3가지:
#  1) 환경 변수를 모두 비운다(env -i). 환경 변수가 남아 있으면 Wine이 "free(): invalid pointer"로 시작부터 죽는다.
#  2) PulseAudio 가짜 소리 장치(null sink)가 없으면 "DirectSound 초기화 실패" 창이 뜬다.
#  3) 전체화면 DirectDraw는 "DirectDraw 객체 생성 실패" → Wine 가상 데스크톱(explorer /desktop=)으로 감싼다.
GAME=${1:-/home/user/gamedata/kakyuusei2}; SIZE=${2:-800x600}
pkill -9 -f AI5WIN.exe; pkill -9 wineserver
pgrep -f "Xvfb :6" >/dev/null || { rm -f /tmp/.X6-lock /tmp/.X11-unix/X6; (Xvfb :6 -screen 0 1280x960x24 >/dev/null 2>&1 &); sleep 3; }
pactl info >/dev/null 2>&1 || { pulseaudio --start --exit-idle-time=-1 --daemonize=yes; sleep 2; pactl load-module module-null-sink sink_name=nul >/dev/null; }
PS=$(pactl info | sed -n 's/Server String: //p')
cd "$GAME" && exec env -i HOME=/root PATH=/usr/bin:/bin DISPLAY=:6 LANG=ja_JP.UTF-8 \
  WINEPREFIX=${WINEPREFIX:-/tmp/wc1} WINEDEBUG=-all PULSE_SERVER=$PS \
  wine explorer /desktop=k,$SIZE AI5WIN.exe
