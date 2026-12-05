exec(open('/tmp/k2run/drive.py').read())
for i in range(12):
    wait(2.5); shot('r%02d'%i)
    if 'Util(138)' in open('/tmp/k2run/log.txt').read(): pass
