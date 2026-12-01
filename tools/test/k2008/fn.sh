fn () 
{ 
    n=$(grep -n "^// ===== FUN_00$1 " K08.decompiled.c | cut -d: -f1);
    [ -z "$n" ] && n=$(grep -n "^// ===== .*@ 00$1" K08.decompiled.c | cut -d: -f1);
    e=$(awk -v s=$n 'NR>s && /^\/\/ ===== /{print NR; exit}' K08.decompiled.c);
    sed -n "$n,$((e-1))p" K08.decompiled.c | grep -v "^\s*$"
}
