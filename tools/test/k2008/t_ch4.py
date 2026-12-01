exec(open('/tmp/k2run/drive.py').read())
wait(10)
n=0
while n<150:
    click(320,370); wait(0.45); n+=1
    if 'choice list' in open('/tmp/k2run/log.txt').read(): break
wait(1); shot('c1'); move(320,185); wait(0.5); shot('c2')
click(320,185); wait(2.5); shot('c3')
for i in range(3): click(320,370); wait(1)
shot('c4')
