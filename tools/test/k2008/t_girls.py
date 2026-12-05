import shutil
shutil.copy('/home/user/gamedata/kakyuusei2/save/FLAG08','/tmp/k2run/save/FLAG08')
exec(open('/tmp/k2run/drive.py').read())
wait(9); shot('g0')
click(320,248); wait(6); move(600,20); wait(0.5); shot('g1')
move(173,155); wait(0.6); shot('g2')
move(44,324); wait(0.6); shot('g3')
x("key Right"); wait(0.5); shot('g4')
click(173,155); wait(5); shot('g5')
