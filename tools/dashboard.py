#!/usr/bin/env python3
"""dashboard.py — live QuakeStop dashboard (host side, Python standard library only).

Receives telemd's JSON telemetry on UDP 47010 and serves a web page:
    tools/dashboard.py -r assets/maps/baybridge.route
    then open http://localhost:8080 in the Windows browser.

The page shows the road ahead (bridges, tunnels, overpasses, junctions and
their no-stop zones), the car and the car behind it, the QuakeStop state,
the S-wave countdown, warning-source votes and process health.
"""
import argparse
import json
import os
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qs_wire as w  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
latest = {'msg': None, 'rx': 0.0}
lock = threading.Lock()


def load_route(path):
    route = {'name': os.path.basename(path), 'segs': [], 'spots': []}
    for line in open(path):
        line = line.split('#', 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        if parts[0] == 'name':
            route['name'] = line[5:].strip()
        elif parts[0] == 'seg':
            route['segs'].append({'a': float(parts[1]), 'b': float(parts[2]), 't': parts[3]})
        elif parts[0] == 'spot':
            route['spots'].append(float(parts[1]))
    return route


def udp_loop(port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(('0.0.0.0', port))
    while True:
        data, _ = s.recvfrom(4096)
        try:
            msg = json.loads(data)
        except ValueError:
            continue
        with lock:
            latest['msg'] = msg
            latest['rx'] = time.time()


def make_handler(route_json):
    page = open(os.path.join(HERE, 'dashboard.html'), 'rb').read()

    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def send(self, code, ctype, body):
            self.send_response(code)
            self.send_header('Content-Type', ctype)
            self.send_header('Cache-Control', 'no-store')
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if self.path == '/':
                self.send(200, 'text/html; charset=utf-8', page)
            elif self.path == '/route':
                self.send(200, 'application/json', route_json)
            elif self.path == '/events':
                self.send_response(200)
                self.send_header('Content-Type', 'text/event-stream')
                self.send_header('Cache-Control', 'no-store')
                self.end_headers()
                try:
                    while True:
                        with lock:
                            msg, rx = latest['msg'], latest['rx']
                        payload = {'link_age': time.time() - rx if rx else None, 'm': msg}
                        self.wfile.write(b'data: ' + json.dumps(payload).encode() + b'\n\n')
                        self.wfile.flush()
                        time.sleep(0.05)
                except (BrokenPipeError, ConnectionResetError):
                    pass
            else:
                self.send(404, 'text/plain', b'not found')
    return H


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('-r', '--route', default=os.path.join(HERE, '..', 'assets', 'maps', 'baybridge.route'))
    ap.add_argument('--udp', type=int, default=w.PORT_TELEM)
    ap.add_argument('--http', type=int, default=8080)
    ap.add_argument('--bind', default='127.0.0.1', help='web server address (default: this PC only)')
    a = ap.parse_args()

    route_json = json.dumps(load_route(a.route)).encode()
    threading.Thread(target=udp_loop, args=(a.udp,), daemon=True).start()
    srv = ThreadingHTTPServer((a.bind, a.http), make_handler(route_json))
    print(f'telemetry on UDP {a.udp}; dashboard at http://localhost:{a.http}  (Ctrl+C to stop)')
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
