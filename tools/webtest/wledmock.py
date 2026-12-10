# A stand-in WLED for trying its web page with tools/webtest when no board runs WLED: serves WLED's
# own page files (../WLED/wled00/data) and answers its JSON requests with a made-up light.
#   python tools/webtest/wledmock.py [port]      (default 8099), then
#   build/webtest/webtest.exe http://127.0.0.1:8099/ 8
import json, os, sys
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler

DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'WLED', 'wled00', 'data')
FX = ['Solid', 'Blink', 'Breathe', 'Wipe', 'Wipe Random', 'Random Colors', 'Sweep', 'Dynamic', 'Colorloop', 'Rainbow',
      'Scan', 'Scan Dual', 'Fade', 'Theater', 'Theater Rainbow', 'Running', 'Saw', 'Twinkle', 'Dissolve', 'Dissolve Rnd']
FXDATA = [''] + ['!,!;!,!;!;01'] * (len(FX) - 1)
PAL = ['Default', '* Random Cycle', '* Color 1', '* Colors 1&2', '* Color Gradient', '* Colors Only', 'Party', 'Cloud',
       'Lava', 'Ocean', 'Forest', 'Rainbow', 'Rainbow Bands', 'Sunset']

state = {'on': True, 'bri': 128, 'transition': 7, 'ps': -1, 'pl': -1,
         'nl': {'on': False, 'dur': 60, 'mode': 1, 'tbri': 0, 'rem': -1}, 'udpn': {'send': False, 'recv': True, 'sgrp': 1, 'rgrp': 1},
         'lor': 0, 'mainseg': 0,
         'seg': [{'id': 0, 'start': 0, 'stop': 30, 'len': 30, 'grp': 1, 'spc': 0, 'of': 0, 'on': True, 'frz': False, 'bri': 255,
                  'cct': 127, 'set': 0, 'col': [[255, 160, 0], [0, 0, 0], [0, 0, 0]], 'fx': 0, 'sx': 128, 'ix': 128, 'pal': 0,
                  'c1': 128, 'c2': 128, 'c3': 16, 'sel': True, 'rev': False, 'mi': False, 'o1': False, 'o2': False, 'o3': False,
                  'si': 0, 'm12': 0, 'lc': 1}]}
info = {'ver': '0.15.0', 'vid': 2412100, 'cn': 'Kriti', 'release': 'mock',
        'leds': {'count': 30, 'pwr': 0, 'fps': 42, 'maxpwr': 850, 'maxseg': 32, 'bootps': 0, 'seglc': [1], 'lc': 1,
                 'rgbw': False, 'wv': 0, 'cct': 0},
        'str': False, 'name': 'WLED mock', 'udpport': 21324, 'simplifiedui': False, 'live': False, 'liveseg': -1, 'lm': '',
        'lip': '', 'ws': -1, 'fxcount': len(FX), 'palcount': len(PAL), 'cpalcount': 0, 'maps': [{'id': 0}],
        'wifi': {'bssid': '00:00:00:00:00:00', 'rssi': -50, 'signal': 100, 'channel': 1, 'ap': False},
        'fs': {'u': 12, 't': 983, 'pmt': 0}, 'ndc': 0, 'arch': 'esp32', 'core': 'v4', 'clock': 240, 'flash': 4,
        'lwip': 0, 'freeheap': 120000, 'uptime': 1000, 'time': '2026-12-4, 12:00:00', 'opt': 79, 'brand': 'WLED',
        'product': 'FOSS', 'mac': '000000000000', 'ip': '127.0.0.1'}


def merge(a, b):
    for k, v in b.items():
        if k == 'seg':
            for s in (v if isinstance(v, list) else [v]):
                i = s.get('id', 0)
                if i < len(a['seg']): a['seg'][i].update({x: y for x, y in s.items() if x != 'id'})
        elif isinstance(v, dict) and isinstance(a.get(k), dict): a[k].update(v)
        elif k != 'v': a[k] = v


class H(BaseHTTPRequestHandler):
    def send(self, code, body, ctype='application/json'):
        if not isinstance(body, bytes): body = (body if isinstance(body, str) else json.dumps(body)).encode()
        self.send_response(code)
        self.send_header('Content-Type', ctype)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def answer(self, path, post=None):
        p = path.split('?')[0]
        if post:
            try: merge(state, json.loads(post))
            except ValueError: pass
            if p.startswith('/json'): return self.send(200, {'success': True} if p != '/json/si' else {'state': state, 'info': info})
        if p in ('/json/si', '/json'): return self.send(200, {'state': state, 'info': info, 'effects': FX, 'palettes': PAL} if p == '/json' else {'state': state, 'info': info})
        if p == '/json/state': return self.send(200, state)
        if p == '/json/info': return self.send(200, info)
        if p in ('/json/effects', '/json/eff'): return self.send(200, FX)
        if p in ('/json/palettes', '/json/pal'): return self.send(200, PAL)
        if p == '/json/fxdata': return self.send(200, FXDATA)
        if p == '/json/palx': return self.send(200, {'m': 0, 'p': {str(i): [[0, 255, 0, 0], [128, 0, 255, 0], [255, 0, 0, 255]] for i in range(6, len(PAL))}})
        if p == '/json/nodes': return self.send(200, {'nodes': []})
        if p == '/json/cfg': return self.send(200, {})
        if p == '/edit': return self.send(200, {'version': info['ver'], 'neverAsk': True})
        if p == '/presets.json': return self.send(200, {'0': {}, '1': {'n': 'Warm', 'on': True, 'bri': 100}})
        f = os.path.normpath(os.path.join(DATA, (p.lstrip('/') or 'index.htm')))
        if f.startswith(os.path.normpath(DATA)) and os.path.isfile(f):
            ext = os.path.splitext(f)[1]
            ct = {'.htm': 'text/html', '.html': 'text/html', '.css': 'text/css', '.js': 'application/javascript'}.get(ext, 'application/octet-stream')
            with open(f, 'rb') as fh: return self.send(200, fh.read(), ct)
        self.send(404, 'Not found', 'text/plain')

    def do_GET(self): self.answer(self.path)

    def do_POST(self):
        n = int(self.headers.get('Content-Length') or 0)
        self.answer(self.path, self.rfile.read(n).decode('utf-8', 'replace'))

    def log_message(self, *a): pass


ThreadingHTTPServer(('127.0.0.1', int(sys.argv[1]) if len(sys.argv) > 1 else 8099), H).serve_forever()
