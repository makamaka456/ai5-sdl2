exec(open('/tmp/k2run/drive.py').read())
wait(6); shot('q0')
for i in range(8):
    click(600,100); wait(1.2)
    if 'choice list' in open('/tmp/k2run/log.txt').read(): break
shot('q1')
x("key Down"); wait(0.3); x("key Return"); wait(4); shot('q2')
for i in range(6):
    click(600,100); wait(1.0)
shot('q3')
click(96,256); wait(1.0); shot('q4')
click(234,255); wait(0.4); shot('q5'); click(319,256); wait(0.4); click(404,256); wait(3); shot('q6')
for i in range(5):
    click(600,100); wait(1.5)
shot('q7')
