#!/usr/bin/env python3
# Serves one test payload to the Windows 11 guest and keeps the results it uploads
import http.server, os, sys
PAYLOAD, RESULTS, PORT = sys.argv[1], sys.argv[2], int(sys.argv[3])
class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k):
        super().__init__(*a, directory=PAYLOAD, **k)
    def do_PUT(self):
        name = os.path.basename(self.path)
        if not name or name.startswith('.'):
            self.send_response(400); self.end_headers(); return
        length = int(self.headers.get('Content-Length', 0))
        with open(os.path.join(RESULTS, name), 'wb') as f:
            f.write(self.rfile.read(length))
        self.send_response(201); self.end_headers()
    def log_message(self, *a):
        pass
http.server.ThreadingHTTPServer(('127.0.0.1', PORT), Handler).serve_forever()
