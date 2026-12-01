#!/bin/bash
# usage: run.sh script.py [ENV=VAL ...]   (starts Xvfb and the game fresh, then runs the driver script)
S=$1; shift
pkill -9 -f build/ai5
pgrep -f "Xvfb :5" >/dev/null || { (Xvfb :5 -screen 0 1280x960x24 >/dev/null 2>&1 &); python3 -c "import time;time.sleep(2)"; }
cd /tmp/k2run; rm -rf save; mkdir -p save; [ -n "$SAVE05" ] && cp /home/user/gamedata/kakyuusei2/save/FLAG05 save/
G=/home/user/gamedata/kakyuusei2
(env DISPLAY=:5 SDL_AUDIODRIVER=dummy AI5_SAVE_DIR=/tmp/k2run/save "$@" /home/user/ai5-sdl2/build/ai5 --game=kakyuusei2008 $G > /tmp/k2run/log.txt 2>&1 &)
python3 $S
pkill -9 -f build/ai5
