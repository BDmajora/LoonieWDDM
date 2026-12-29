# poke.py <qmp socket> <seconds>: asks QEMU something harmless twenty times a second
import socket, sys, time, json
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); f = s.makefile('rw'); f.readline()
f.write('{"execute":"qmp_capabilities"}\n'); f.flush(); f.readline(); end = time.time() + float(sys.argv[2])
while time.time() < end:
    f.write('{"execute":"query-status"}\n'); f.flush(); f.readline(); time.sleep(.05)
