#!/bin/bash
# 2008판 대본 자동 시험: 대본을 하나씩 바로 시작(AI5_REDIRECT_MES="open.mes=<대본>" — 2008은 시작 대본이 OPEN.MES. main.mes로 하면 장면이 안 뜨고 평범한 시작으로 감) → 무작위 입력 N번 → 결과·경고 기록
# 사용: sweep_all.sh <대본 목록> <결과 폴더> [입력 횟수=120] [DISPLAY=:5]
LIST=$1; OUT=$2; N=${3:-120}; export DISPLAY=${4:-:5}
G=/home/user/gamedata/kakyuusei2; BIN=/home/user/ai5-sdl2/build/ai5
SV=/tmp/k2sw_${DISPLAY//:/}
mkdir -p "$OUT/logs"; RES="$OUT/result.txt"; touch "$RES"
for f in $(cat "$LIST"); do
  grep -q "^$f " "$RES" 2>/dev/null && continue
  rm -rf $SV; mkdir -p $SV
  L="$OUT/logs/$f.log"
  cd "$G"
  env AI5_SAVE_DIR=$SV AI5_REDIRECT_MES="open.mes=$f" SDL_AUDIODRIVER=dummy DISPLAY=$DISPLAY "$BIN" --game=kakyuusei2008 "$G" > "$L" 2>&1 < /dev/null &
  PID=$!; sleep 4
  xdotool keydown ctrl
  alive=1; rc=-
  for i in $(seq 1 $N); do
    kill -0 $PID 2>/dev/null || { alive=0; wait $PID; rc=$?; break; }
    r=$((RANDOM % 10))
    if [ $((RANDOM % 25)) -eq 0 ]; then xdotool mousemove 885 687 click 1
    elif [ $r -lt 6 ]; then xdotool mousemove 640 620 click 1
    elif [ $r -lt 8 ]; then for k in $(seq 0 $((RANDOM % 6))); do xdotool key Down; done; xdotool key Return
    else xdotool mousemove $((120 + RANDOM % 960)) $((120 + RANDOM % 720)) click 1; fi
    sleep 0.05
  done
  xdotool keyup ctrl
  kill -9 $PID 2>/dev/null; wait $PID 2>/dev/null
  err=$(grep -aciE "error|fatal|abort|assert" "$L")
  first=$(grep -aiE "error|fatal|abort|assert" "$L" | head -1 | cut -c1-160)
  echo "$f alive=$alive rc=$rc err=$err $first" >> "$RES"
done
echo DONE >> "$RES"
