#!/bin/bash
# game-keys.sh <게임이름> <게임폴더> <대본 묶음 파일...>
# 대본을 전부 풀어(mesdis) 키 확인 호출(System.function[18] / System.check_input)의 키 번호별 횟수를 센다.
# 가상 버튼·패드 맵핑이 대본이 실제 읽는 키와 맞는지 볼 때 쓴다. 필요: /tmp/re/arcdump, /tmp/re/mesdis (tools/re/README-ko.md)
# 키 번호(엔진 enum): 0 결정 1 취소(ESC·오른쪽 클릭) 2~5 방향 6 Shift 7 Ctrl 9 Space 10 Backspace 11 PgUp 12 PgDn
#   (노노무라는 자기 표: 8 Space 9 Backspace — src/nonomura.c key_down)
G=$1; D=$2; shift 2
O=/tmp/keys_$G; rm -rf $O; mkdir -p $O; cd $O
for A in "$@"; do
  for N in $(/tmp/re/arcdump $D/$A 2>/dev/null | awk '{print $1}' | grep -i "\.mes$"); do
    /tmp/re/arcdump $D/$A $N $O/$N >/dev/null 2>&1 && /tmp/re/mesdis $G $O/$N > $O/$N.txt 2>/dev/null
  done
done
echo "대본 $(ls $O/*.txt 2>/dev/null | wc -l)개, 결과 폴더 $O"
cat $O/*.txt 2>/dev/null | grep -o "function\[18\]([^)]*)\|check_input([^)]*)" | sed 's/ //g' | sort | uniq -c | sort -rn | head -20
