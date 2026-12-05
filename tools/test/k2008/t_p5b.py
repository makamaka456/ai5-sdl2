import shutil
shutil.copy('/home/user/gamedata/kakyuusei2/save/FLAG08','/tmp/k2run/save/FLAG08')
exec(open('/tmp/k2run/drive.py').read())
wait(9)
click(320,248); wait(6); click(173,155); wait(5)
click(150,115); wait(4)
click(60,325); wait(8)
for i in range(8):
    shot('q%d'%i); click(320,200); wait(2.5)
