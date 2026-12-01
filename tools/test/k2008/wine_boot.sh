#!/bin/bash
# 원본을 Wine으로 띄워 타이틀까지 가는 도우미. 저장 파일이 없다는 경고창(FLAG00…)을 계속 눌러 넘긴다.
# 사용: wine_boot.sh [게임폴더(링크 모음 /tmp/k2wine)]  → DISPLAY :6, 게임 창 포커스까지
F=${1:-/tmp/k2wine}
(nohup $(dirname $0)/wine_orig.sh $F 640x480 >/tmp/wo.log 2>&1 &)
export DISPLAY=:6
sleep 20
for i in $(seq 1 26); do xdotool mousemove 322 273 click 1; sleep 2; done
W=$(xdotool search --onlyvisible --name "AI5WIN\|???" 2>/dev/null | tail -1)
xdotool windowfocus $W 2>/dev/null
