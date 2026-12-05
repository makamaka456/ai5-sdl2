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
for k in ['Down','Down','Down','Down']:
    x("key "+k); wait(0.4)
shot('k1')                         # keyboard: row 3 -> scrolled by one
x("click 5"); wait(0.5); x("click 5"); wait(0.5); shot('k2')   # wheel down
x("click 4"); wait(0.5); shot('k3')   # wheel up
x("key Up"); wait(0.4); x("key Up"); wait(0.4); x("key Up"); wait(0.4); shot('k4')
x("key Return"); wait(3); shot('k5')
for i in range(4):
    click(600,100); wait(2)
room_other()
click(150,364); wait(3); shot('k6')   # load list
click(150,324); wait(6); shot('k7')
