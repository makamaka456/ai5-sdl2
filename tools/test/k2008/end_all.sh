#!/bin/bash
# runs the 12 girl endings + the no-ending case through 44C_END.MES (K8_DEBUG_SYSVAR16 sets the winner's affection)
# usage: end_all.sh [seconds per case]   results in /tmp/k2end/<name>/
SECS=${1:-150}; export SECS
D=$(dirname $(readlink -f $0))
rm -rf /tmp/k2end; mkdir -p /tmp/k2end
# name:sysvar16 index (0 = nobody over 100)
for c in d_end:212 b_end:210 j_end:211 l_end:209 k_end:208 h_end:207 c_end:206 g_end:204 i_end:203 e_end:202 a_end:201 f_end:200 end_end:0; do
  n=${c%%:*}; i=${c##*:}; export TAG=$n
  V=""; [ $i != 0 ] && V="K8_DEBUG_SYSVAR16=$i:120"
  bash $D/run.sh $D/t_end.py AI5_REDIRECT_MES=open.mes=44C_END.MES AI5_LOG_MES=1 K8_DEBUG_VOICE=1 NN_TEST_LIB=1 K8_DEBUG_VAR16=7:1502,19:2330,4:1,12:150 $V >/dev/null 2>&1
  mkdir -p /tmp/k2end/$n; mv /tmp/k2run/${n}_*.png /tmp/k2end/$n/ 2>/dev/null; cp /tmp/k2run/log.txt /tmp/k2end/$n/log.txt
  echo "$n: $(grep -E 'load MES' /tmp/k2end/$n/log.txt | awk '!s[$0]++' | tr '\n' ' ') | save points: $(grep -c 'save point' /tmp/k2end/$n/log.txt) | errors: $(grep -ci -E 'error|\*ERROR' /tmp/k2end/$n/log.txt)" >> /tmp/k2end/summary.txt
done
echo done >> /tmp/k2end/summary.txt
