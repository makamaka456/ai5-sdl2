exec(open('/tmp/k2run/drive.py').read())
def room_other():
    click(320,388); wait(0.8); click(320,388); wait(0.8); click(320,388); wait(0.8)
    click(150,364); wait(2)
wait(9)
click(320,150); wait(1)
click(320,320); wait(6)
click(600,100); wait(1.5); click(600,100); wait(2); click(600,100); wait(2)
room_other()
click(150,344); wait(3)          # save
click(150,324); wait(3); move(600,150); shot('v1')   # slot 1
for i in range(4):
    click(600,100); wait(2)
shot('v2')
room_other()
click(150,364); wait(3); move(150,324); wait(0.5); shot('v3')   # load list
click(150,344); wait(2); shot('v4')   # empty slot: nothing
click(150,324); wait(6); shot('v5')   # slot 1
click(600,100); wait(2); shot('v6')
