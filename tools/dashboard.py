#!/usr/bin/env python3
"""dashboard.py — live QuakeStop dashboard (host side, Python standard library only).

Receives telemd's JSON telemetry on UDP 47010 and serves a web page:
    tools/dashboard.py -r assets/maps/baybridge.route
    then open http://localhost:8080 in the Windows browser.

The page shows the road ahead (bridges, tunnels, overpasses, junctions and
their no-stop zones), the car and the car behind it, the QuakeStop state and
stop plan, the S-wave countdown, warning-source votes, the AI's verdict,
time charts, process health, an event log and the live QNX console.

Demo buttons run a fixed list of commands on this PC (the injectors, and
`ssh qnx slay ...` fault tests). Nothing from the browser is passed to a
shell, and the server listens on 127.0.0.1 only unless --bind is given.
    --no-actions   hide the buttons      --no-console   don't tail the QNX log
"""
import argparse
import json
import os
import socket
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qs_wire as w  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
latest = {'msg': None, 'rx': 0.0}
lock = threading.Lock()
history = []            # last 60 s of telemetry, so a reloaded page keeps its charts

# ---- log ring shared by the QNX console and the demo actions ----
log_lines = []          # (id, unix time, source, text)
log_next = [1]
log_lock = threading.Lock()


def log(src, text):
    with log_lock:
        log_lines.append((log_next[0], time.time(), src, text.rstrip()[:300]))
        log_next[0] += 1
        del log_lines[:-600]


def log_since(last_id):
    with log_lock:
        return [l for l in log_lines if l[0] > last_id]


def load_route(path):
    route = {'name': os.path.basename(path), 'file': os.path.basename(path), 'segs': [], 'spots': []}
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
            history.append(msg)
            t0 = msg.get('t', 0) - 60000
            while history and (history[0].get('t', 0) < t0 or history[0].get('t', 0) > msg.get('t', 0)):
                history.pop(0)


def console_loop():
    """Follow /tmp/qs.log on QNX (the daemons' output) over ssh."""
    noisy = ('car: pos', 'Password', 'password')
    while True:
        try:
            p = subprocess.Popen(['ssh', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=5', 'qnx',
                                  'tail -n 0 -F /tmp/qs.log 2>/dev/null'],
                                 stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
            for line in p.stdout:
                if line.strip() and not any(n in line for n in noisy):
                    log('qnx', line)
            p.wait()
        except OSError:
            pass
        time.sleep(3)


# ---- demo actions: fixed commands only ----
def ctl(command):
    """A fixed command for QuakeStop's control device on QNX."""
    return ['ssh', 'qnx', f'echo "{command}" > /dev/quakestop/ctl']


def build_actions(route_file, start_pos):
    py = sys.executable
    al = [py, os.path.join(HERE, 'inject_alerts.py')]
    sh = [py, os.path.join(HERE, 'inject_shake.py')]
    real = os.path.join(HERE, 'ai', 'data', 'openeew', 'pinotepa2018_000.csv')
    acts = {
        'warning':    ('Earthquake warning (S-wave in 10 s)', [al + ['valid', '--eta', '10']]),
        'quake':      ('Warning + shaking (2 of 3)', [al + ['valid', '--eta', '8'], sh + ['--s-at', '7', '--peak', '0.3']]),
        'blind':      ('Shaking, no warning (blind zone)', [sh + ['--s-at', '3', '--peak', '0.35']]),
        'pothole':    ('Pothole 0.4 g', [sh + ['--event', 'pothole', '--amp', '0.4', '--duration', '8', '--seed', '3']]),
        'bump':       ('Speed bump 0.3 g', [sh + ['--event', 'speed_bump', '--amp', '0.3', '--duration', '8', '--seed', '4']]),
        'braking':    ('Hard braking 0.4 g', [sh + ['--event', 'braking', '--amp', '0.4', '--duration', '8', '--seed', '5']]),
        'peer':       ('Peer car 101 felt a quake (no official warning)', [al + ['peer']]),
        'peer_quake': ('Peer car warning, own shaking 6 s later', [al + ['peer'],
                                                                    sh + ['--s-at', '6', '--peak', '0.3']]),
        'attacks':    ('Fake / stale / replayed warnings', [al + ['all']]),
        # Faults go through QuakeStop's own resource manager /dev/quakestop/ctl
        # (telemd checks each command and never touches superd or itself).
        'kill_smrmd': ('Kill smrmd (decision core)', [ctl('kill smrmd')]),
        'freeze_veh': ('Freeze vehicled', [ctl('stop vehicled')]),
        'kill_aid':   ('Kill aid (AI)', [ctl('kill aid')]),
        'hog':        ('CPU hog: 8 busy threads, 20 s', [ctl('hog 20')]),
        # the hog starts 2 s late: the alert injector needs ssh (priority 10) first
        'quake_hog':  ('Quake while every CPU is busy', [ctl('hog 25 2'), al + ['valid', '--eta', '8'],
                                                         sh + ['--s-at', '7', '--peak', '0.3']]),
    }
    for i, pos in enumerate(start_pos):
        acts['restart' if i == 0 else f'restart{i}'] = (
            f'Restart: car at {pos} m, 60 km/h',
            [[os.path.join(ROOT, 'scripts', 'qs-restart.sh'), route_file, str(pos), '60']])
    if os.path.exists(real):
        acts['real'] = ('Real earthquake record (Pinotepa 2018)',
                        [sh + ['--replay', real, '--peak', '0.3', '--before', '15', '--duration', '30']])
    return acts


running = set()
MAPS = os.path.join(ROOT, 'assets', 'maps')
PREVIEW = {'on': False}


def route_files():
    return sorted(f for f in os.listdir(MAPS) if f.endswith('.route'))


def run_scenario(route_file, pos, kmh, eta):
    """Start one scenario. With --preview the host preview (tools/hostpreview, not QNX)
    runs it; otherwise QuakeStop is restarted on the QNX target and the warning and
    shaking are injected with the normal tools. Every value was checked by the caller."""
    title = f'Scenario: {route_file} from {pos} m at {kmh} km/h, ' + (f'warning {eta} s before the shaking' if eta else 'no warning')
    if PREVIEW['on']:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.sendto(f'RUN {route_file} {pos} {kmh} {eta}'.encode(), ('127.0.0.1', 47050))
        log('cmd', '▶ ' + title + ' (host preview)')
        running.discard('scenario')
        return
    py = sys.executable
    al = [py, os.path.join(HERE, 'inject_alerts.py')]
    sh = [py, os.path.join(HERE, 'inject_shake.py')]
    run_action('scenario', title + ' — restarting QuakeStop',
               [[os.path.join(ROOT, 'scripts', 'qs-restart.sh'), route_file, str(pos), str(kmh)]])
    running.add('scenario')
    time.sleep(2)
    if eta:
        run_action('scenario', 'warning + shaking', [al + ['valid', '--eta', str(eta)], sh + ['--s-at', str(eta), '--peak', '0.35']])
    else:
        run_action('scenario', 'shaking, no warning', [sh + ['--s-at', '2', '--peak', '0.35']])



def run_action(key, title, cmds):
    log('cmd', f'▶ {title}')

    def one(cmd):
        try:
            p = subprocess.Popen(cmd, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            for line in p.stdout:
                if line.strip() and ' s  peak ' not in line and 'assword' not in line:
                    log('out', line)
            p.wait()
            if p.returncode:
                log('out', f'(exit code {p.returncode})')
        except OSError as e:
            log('out', f'cannot run: {e}')

    ths = [threading.Thread(target=one, args=(c,), daemon=True) for c in cmds]
    for t in ths:
        t.start()
    for t in ths:
        t.join()
    running.discard(key)
    log('cmd', f'■ {title} done')


def make_handler(route_json, actions):
    page_path = os.path.join(HERE, 'dashboard.html')
    act_json = json.dumps([{'key': k, 'title': v[0]} for k, v in actions.items()]).encode()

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
                self.send(200, 'text/html; charset=utf-8', open(page_path, 'rb').read())
            elif self.path in ('/v2', '/3d', '/v3', '/qnx'):
                self.send(200, 'text/html; charset=utf-8', open(os.path.join(HERE, 'dashboard3d.html'), 'rb').read())
            elif self.path == '/passenger':
                self.send(200, 'text/html; charset=utf-8', open(os.path.join(HERE, 'passenger.html'), 'rb').read())
            elif self.path == '/route':
                self.send(200, 'application/json', route_json)
            elif self.path == '/routes':
                self.send(200, 'application/json', json.dumps(route_files()).encode())
            elif self.path.startswith('/route?name='):
                name = self.path.split('=', 1)[1]
                if name not in route_files():
                    self.send(404, 'text/plain', b'unknown route')
                    return
                self.send(200, 'application/json', json.dumps(load_route(os.path.join(MAPS, name))).encode())
            elif self.path == '/history':
                with lock:
                    body = json.dumps(history).encode()
                self.send(200, 'application/json', body)
            elif self.path == '/actions':
                self.send(200, 'application/json', act_json)
            elif self.path == '/events':
                self.send_response(200)
                self.send_header('Content-Type', 'text/event-stream')
                self.send_header('Cache-Control', 'no-store')
                self.end_headers()
                last = max(0, log_next[0] - 40)          # a little history for a new page
                try:
                    while True:
                        with lock:
                            msg, rx = latest['msg'], latest['rx']
                        new = log_since(last)
                        if new:
                            last = new[-1][0]
                        payload = {'link_age': time.time() - rx if rx else None, 'm': msg,
                                   'log': [[t, s, x] for _, t, s, x in new], 'running': sorted(running)}
                        self.wfile.write(b'data: ' + json.dumps(payload).encode() + b'\n\n')
                        self.wfile.flush()
                        time.sleep(0.05)
                except (BrokenPipeError, ConnectionResetError):
                    pass
            else:
                self.send(404, 'text/plain', b'not found')

        def do_POST(self):
            if self.path == '/scenario':
                origin = self.headers.get('Origin', '')
                if origin and not origin.endswith(f':{self.server.server_port}'):
                    self.send(403, 'text/plain', b'forbidden')
                    return
                try:
                    n = int(self.headers.get('Content-Length', '0'))
                    q = json.loads(self.rfile.read(min(n, 2000)) or b'{}')
                    rf = str(q.get('route', ''))
                    pos = int(float(q.get('pos', 0)))
                    kmh = int(float(q.get('kmh', 60)))
                    eta = int(float(q.get('eta', 9)))
                except (ValueError, TypeError):
                    self.send(400, 'text/plain', b'bad scenario')
                    return
                if rf not in route_files() or not (0 <= pos <= 20000) or not (10 <= kmh <= 130) or not (0 <= eta <= 30):
                    self.send(400, 'text/plain', b'bad scenario')
                    return
                if 'scenario' in running:
                    self.send(409, 'text/plain', b'already running')
                    return
                running.add('scenario')
                threading.Thread(target=run_scenario, args=(rf, pos, kmh, eta), daemon=True).start()
                self.send(200, 'text/plain', b'ok')
                return
            key = self.path.rsplit('/', 1)[-1]
            if not self.path.startswith('/run/') or key not in actions:
                self.send(404, 'text/plain', b'unknown action')
                return
            # same-origin check: a page from another site must not trigger demo commands
            origin = self.headers.get('Origin', '')
            if origin and not origin.endswith(f':{self.server.server_port}'):
                self.send(403, 'text/plain', b'forbidden')
                return
            if key in running:
                self.send(409, 'text/plain', b'already running')
                return
            running.add(key)
            title, cmds = actions[key]
            threading.Thread(target=run_action, args=(key, title, cmds), daemon=True).start()
            self.send(200, 'text/plain', b'ok')
    return H


fleet = {'sent': 0, 'last': None}     # peer warnings this car sent (W2)


def fleet_loop(port):
    """aid's peer warnings to other QuakeStop cars. In the demo there is one car,
    so the dashboard stands in for the fleet and shows what was sent."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(('0.0.0.0', port))
    while True:
        data, _ = s.recvfrom(4096)
        if len(data) != w.ALERT.size:
            continue
        f = w.ALERT.unpack(data)
        if f[0] != w.ALERT_MAGIC:
            continue
        with lock:
            fleet['sent'] += 1
            fleet['last'] = {'car': f[1], 'intensity': round(f[12], 1), 'rx': time.time()}
        log('cmd', f'📡 this car warned the fleet: peer warning as car {f[1]}, measured intensity {f[12]:.1f}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('-r', '--route', default=os.path.join(HERE, '..', 'assets', 'maps', 'baybridge.route'))
    ap.add_argument('--udp', type=int, default=w.PORT_TELEM)
    ap.add_argument('--http', type=int, default=8080)
    ap.add_argument('--bind', default='127.0.0.1', help='web server address (default: this PC only)')
    ap.add_argument('--start-pos', default=None, help='car start(s) for the Restart buttons, e.g. 700,150 (m)')
    ap.add_argument('--no-actions', action='store_true', help='no demo buttons')
    ap.add_argument('--no-console', action='store_true', help='do not follow the QNX log over ssh')
    ap.add_argument('--preview', action='store_true',
                    help='scenarios go to the host preview (tools/hostpreview, not QNX) instead of the QNX target')
    a = ap.parse_args()
    PREVIEW['on'] = a.preview

    route = load_route(a.route)
    if a.start_pos:
        starts = [int(float(x)) for x in a.start_pos.split(',')]
    else:
        starts = [700, 150] if 'baybridge' in route['file'] else [300, 1000]
    actions = {} if a.no_actions else build_actions(route['file'], starts)
    threading.Thread(target=udp_loop, args=(a.udp,), daemon=True).start()
    threading.Thread(target=fleet_loop, args=(w.PORT_FLEET,), daemon=True).start()
    if not a.no_console:
        threading.Thread(target=console_loop, daemon=True).start()
    srv = ThreadingHTTPServer((a.bind, a.http), make_handler(json.dumps(route).encode(), actions))
    print(f'telemetry on UDP {a.udp}; dashboard at http://localhost:{a.http}  (Ctrl+C to stop)')
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
