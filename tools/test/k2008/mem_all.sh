#!/bin/bash
# for the 13 girls: open <GIRL>_M.MES with every unlock flag on, play every scene of the list, check it returns to the menu
D=$(dirname $(readlink -f $0)); GIRLS=${*:-AI MAHOKO MAKI MAYUMI MIKO MINATU MIYUKI MIZUHO NANA REIKO RYOKO SIZUKA TINA}; [ -z "$KEEP" ] && rm -rf /tmp/k2mem; mkdir -p /tmp/k2mem
for g in $GIRLS; do
  F=$(cat /tmp/k2dis/${g}_M.txt /tmp/k2dis/${g}_CG.txt | grep -o 'var4\[[0-9]*\] == 1' | grep -o '[0-9]*' | sort -un | awk '$1>=100{printf "%s%s:1",(n++?",":""),$1}')
  A=$(grep -o 'var16\[0\] = [0-9]*' /tmp/k2dis/${g}_M.txt | head -1 | grep -o '[0-9]*$'); B=$(grep -o 'var16\[1\] = [0-9]*' /tmp/k2dis/${g}_M.txt | head -1 | grep -o '[0-9]*$')
  N=$((B-A+1)); [ $N -gt 0 ] || N=${DEFN:-9}
  export TAG=$g NENT=$N
  bash $D/run.sh $D/t_mem3.py AI5_REDIRECT_MES=open.mes=${g}_M.MES K8_DEBUG_VOICE=1 NN_TEST_LIB=1 K8_DEBUG_VAR16=7:1502,19:2330,4:1,12:150 K8_DEBUG_VAR4=$F > /tmp/k2mem/$g.out 2>&1
  mkdir -p /tmp/k2mem/$g; mv /tmp/k2run/${g}_*.png /tmp/k2mem/$g/ 2>/dev/null; cp /tmp/k2run/log.txt /tmp/k2mem/$g/log.txt
  echo "$g: scenes=$N back=$(grep -c ' back ' /tmp/k2mem/$g.out) notback=$(grep -c NOT_BACK /tmp/k2mem/$g.out) errors=$(grep -ci 'error' /tmp/k2mem/$g/log.txt)" >> /tmp/k2mem/summary.txt
done
echo "done $GIRLS" >> /tmp/k2mem/summary.txt
