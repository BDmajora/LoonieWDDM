#!/usr/bin/env python3
# PROJECT:     LoonieWDDM
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Print looniewddm-report.html to PDF with a private headless Firefox
# COPYRIGHT:   Copyright 2026 LoonieWDDM contributors
import base64, http.server, json, os, socket, subprocess, tempfile, threading, time

here = os.path.dirname(os.path.abspath(__file__))
name = 'looniewddm-report'


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a): super().__init__(*a, directory=here)
    def log_message(self, *a): pass


def free_port():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
port = free_port()
# In the home folder, because Firefox installed as a snap cannot read /tmp
with tempfile.TemporaryDirectory(prefix='lwddm-firefox-', dir=os.environ.get('LDX_PROFILE_DIR', os.path.expanduser('~'))) as profile:
    with open(profile + '/user.js', 'w') as f:
        f.write('user_pref("marionette.port", %d);\n' % port)
    firefox = subprocess.Popen(['firefox', '--headless', '--no-remote', '--marionette', '--profile', profile],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(120):
            try:
                s = socket.create_connection(('127.0.0.1', port), 60)
                break
            except OSError:
                time.sleep(0.5)
        else:
            raise SystemExit('Firefox did not start')
        f = s.makefile('rwb')

        def receive():
            size = b''
            while (c := f.read(1)) != b':':
                if not c: raise SystemExit('Firefox closed the connection')
                size += c
            return json.loads(f.read(int(size)))

        count = 0

        def call(command, **args):
            global count
            count += 1
            data = json.dumps([0, count, command, args]).encode()
            f.write(b'%d:%s' % (len(data), data)); f.flush()
            _, _, error, value = receive()
            if error: raise SystemExit(error)
            return value

        receive()
        call('WebDriver:NewSession')
        call('WebDriver:Navigate', url='http://127.0.0.1:%d/%s.html' % (server.server_port, name))
        pdf = call('WebDriver:Print', page={'width': 21.0, 'height': 29.7}, background=True, shrinkToFit=False,
                   margin={'top': 1.7, 'bottom': 1.8, 'left': 1.6, 'right': 1.6})
        with open(profile + '/plain.pdf', 'wb') as out:
            out.write(base64.b64decode(pdf['value'] if isinstance(pdf, dict) else pdf))
        # Firefox prints no page numbers, so Ghostscript adds them
        number = ('<< /EndPage { exch 1 add 10 string cvs exch 2 lt { gsave initgraphics /Times-Roman findfont 9 scalefont setfont '
                  '298 28 moveto dup stringwidth pop 2 div neg 0 rmoveto show grestore true } { pop false } ifelse } >> setpagedevice')
        with open(profile + '/plain.pdf', 'rb') as source:
            subprocess.run(['gs', '-q', '-dNOPAUSE', '-dBATCH', '-sDEVICE=pdfwrite', '-sOutputFile=%s/%s.pdf' % (here, name),
                            '-c', number, '-f', '-'], stdin=source, check=True)
        call('Marionette:Quit', flags=['eForceQuit'])
        firefox.wait(20)
    finally:
        if firefox.poll() is None: firefox.terminate(); firefox.wait(20)
