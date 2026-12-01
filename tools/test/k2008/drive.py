import subprocess,time,sys
def x(cmd): subprocess.run("DISPLAY=:5 xdotool "+cmd,shell=True)
def shot(n): subprocess.run(f"DISPLAY=:5 import -window root -crop 640x480+320+240 /tmp/k2run/{n}.png",shell=True)
def wait(s): time.sleep(s)
OX,OY=320,240
def move(a,b): x(f"mousemove {OX+a} {OY+b}")
def click(a,b): move(a,b); wait(0.2); x("click 1")
