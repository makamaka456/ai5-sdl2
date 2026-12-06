# ending test: t_end.py <tag> [seconds]; click through and screenshot every few seconds
import sys
exec(open('/tmp/k2run/drive.py').read())
import os
tag = os.environ.get('TAG', 'e')
secs = int(os.environ.get('SECS', '90'))
wait(4)
t = 0
n = 0
while t < secs:
    click(320, 330); wait(0.25); t += 0.45
    if int(t) % 6 == 0 and int(t) != n:
        n = int(t); shot('%s_%03d' % (tag, n))
shot(tag + '_last')
