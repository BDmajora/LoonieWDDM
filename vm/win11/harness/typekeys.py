#!/usr/bin/env python3
# Types text into a QEMU guest through the monitor's sendkey command
import socket, sys, time
SHIFTED = {'!':'1','@':'2','#':'3','$':'4','%':'5','^':'6','&':'7','*':'8','(':'9',')':'0','_':'minus','+':'equal',
           '{':'bracket_left','}':'bracket_right','|':'backslash',':':'semicolon','"':'apostrophe','<':'comma','>':'dot','?':'slash','~':'grave_accent'}
PLAIN = {' ':'spc','-':'minus','=':'equal','[':'bracket_left',']':'bracket_right','\\':'backslash',';':'semicolon',"'":'apostrophe',
         ',':'comma','.':'dot','/':'slash','`':'grave_accent','\n':'ret'}
def key(ch):
    if ch.isalpha():
        return ('shift-' if ch.isupper() else '') + ch.lower()
    if ch.isdigit():
        return ch
    if ch in PLAIN:
        return PLAIN[ch]
    if ch in SHIFTED:
        return 'shift-' + SHIFTED[ch]
    raise SystemExit('cannot type %r' % ch)
def send(sock, cmd):
    s = socket.socket(socket.AF_UNIX); s.connect(sock); s.recv(4096); s.sendall((cmd + '\n').encode()); time.sleep(0.06); s.close()
sock = sys.argv[1]
for arg in sys.argv[2:]:
    if arg.startswith('@key:'):
        send(sock, 'sendkey ' + arg[5:]); time.sleep(0.8)
    elif arg.startswith('@sleep:'):
        time.sleep(float(arg[7:]))
    else:
        for ch in arg:
            send(sock, 'sendkey ' + key(ch))
