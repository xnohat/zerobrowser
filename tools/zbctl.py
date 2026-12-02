#!/usr/bin/env python3
"""Drive zerobrowser from a script or from Claude Code.

  zbctl.py start [--screen] [-t SECONDS] [URL]   launch (off-screen by default) and wait until ready
  zbctl.py stop | status
  zbctl.py shot OUT.png              screenshot of the whole UI (framebuffer, what the user sees)
  zbctl.py keys '<keys>' ...         press keys like the user (see zbtest.py for tokens)
  zbctl.py tabs                      page targets in the engine (* = tab on screen)
  zbctl.py url | title | text [N]    active tab: URL, title, visible text (first N chars, default 3000)
  zbctl.py goto URL                  navigate the active tab
  zbctl.py eval 'JS'                 evaluate in the active tab, print the JSON result
  zbctl.py click SELECTOR | click X Y   click an element (center) or CSS-pixel coordinates
  zbctl.py type 'text'               insert text into the focused element
  zbctl.py pageshot OUT.png          Chromium screenshot of the page area only
  zbctl.py cdp METHOD ['{json}']     raw CDP call on the active tab

Needs zerobrowser running with ZB_CDP_PORT (start does that, via run-test.sh).
"""
import base64, json, os, socket, struct, subprocess, sys, time, urllib.request

HERE = os.path.dirname(os.path.realpath(__file__))
STATE = '/tmp/zerobrowser-cdp'


def state():
    try:
        port, *tid = open(STATE).read().split()
        return int(port), (tid[0] if tid else '')
    except (OSError, ValueError):
        sys.exit('zerobrowser is not running with a CDP port (zbctl.py start)')


def http_json(path):
    port, _ = state()
    with urllib.request.urlopen('http://127.0.0.1:%d%s' % (port, path), timeout=5) as r:
        return json.load(r)


class WS:
    """Minimal websocket client (text frames only), enough for CDP."""

    def __init__(self, port, path):
        self.s = socket.create_connection(('127.0.0.1', port), timeout=30)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(('GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                        'Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n' % (path, port, key)).encode())
        hdr = b''
        while b'\r\n\r\n' not in hdr:
            c = self.s.recv(1)
            if not c:
                raise ConnectionError('websocket handshake failed')
            hdr += c
        if b' 101 ' not in hdr.split(b'\r\n')[0]:
            raise ConnectionError(hdr.decode(errors='replace'))
        self.id = 0

    def _read(self, n):
        b = b''
        while len(b) < n:
            c = self.s.recv(n - len(b))
            if not c:
                raise ConnectionError('websocket closed')
            b += c
        return b

    def send(self, text):
        d = text.encode()
        n = len(d)
        h = bytes([0x81]) + (bytes([0x80 | n]) if n < 126 else
                             struct.pack('!BH', 0x80 | 126, n) if n < 65536 else struct.pack('!BQ', 0x80 | 127, n))
        m = os.urandom(4)
        self.s.sendall(h + m + bytes(b ^ m[i % 4] for i, b in enumerate(d)))

    def recv(self):
        data = b''
        while True:
            b0, b1 = self._read(2)
            n = b1 & 127
            if n == 126:
                n = struct.unpack('!H', self._read(2))[0]
            elif n == 127:
                n = struct.unpack('!Q', self._read(8))[0]
            data += self._read(n)
            if b0 & 0x80:
                return data.decode()

    def call(self, method, params=None):
        self.id += 1
        self.send(json.dumps({'id': self.id, 'method': method, 'params': params or {}}))
        while True:
            m = json.loads(self.recv())
            if m.get('id') == self.id:
                if 'error' in m:
                    sys.exit('CDP error: %s' % m['error'].get('message'))
                return m.get('result', {})


def page():
    port, tid = state()
    if not tid:
        sys.exit('no active tab yet')
    return WS(port, '/devtools/page/' + tid)


def ev(js):
    r = page().call('Runtime.evaluate', {'expression': js, 'returnByValue': True, 'awaitPromise': True,
                                         'userGesture': True})
    if 'exceptionDetails' in r:
        sys.exit('JS error: %s' % r['exceptionDetails'].get('exception', {}).get('description', r['exceptionDetails']))
    return r.get('result', {}).get('value')


def start(args):
    env = dict(os.environ)
    life = '3600'
    while args and args[0].startswith('-'):
        a = args.pop(0)
        if a == '--screen':
            env['ZB_SCREEN'] = '1'
        elif a == '-t':
            life = args.pop(0)
    subprocess.Popen([os.path.join(HERE, 'run-test.sh'), '-t', life] + args, env=env, start_new_session=True,
                     stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1)
    for _ in range(120):
        try:
            if state()[1] and http_json('/json/version'):
                for _ in range(40):         # let the first page finish loading
                    try:
                        if ev('document.readyState') == 'complete' and ev('location.href') != 'about:blank' or not args:
                            break
                    except (SystemExit, OSError):
                        pass
                    time.sleep(0.5)
                print('ready, port %d, active tab %s' % state())
                return
        except (SystemExit, OSError):
            pass
        time.sleep(0.5)
    sys.exit('zerobrowser did not come up; see /tmp/zb.out and /tmp/zbchrome.log')


def main(a):
    cmd = a[0] if a else 'help'
    if cmd == 'start':
        start(a[1:])
    elif cmd == 'stop':
        # zerobrowser first, so run-test.sh (its parent) reaps it and exits by itself
        subprocess.run(['pkill', '-x', 'zerobrowser'])
        time.sleep(1.5)
        subprocess.run(['pkill', '-f', 'tools/run-test.sh'])
        subprocess.run(['pkill', '-9', '-f', 'chromium-headless-[s]hell'])
        try:
            os.unlink(STATE)
        except OSError:
            pass
    elif cmd == 'status':
        port, tid = state()
        print('port %d, active tab %s, %s' % (port, tid, http_json('/json/version').get('Browser')))
    elif cmd in ('shot', 'keys'):
        if cmd == 'shot' and not os.environ.get('ZB_FB') and not os.path.exists('/tmp/zbfb'):
            os.environ['ZB_FB'] = '/dev/fb0'
        subprocess.run([sys.executable, os.path.join(HERE, 'zbtest.py')] + a, check=True)
    elif cmd == 'tabs':
        _, tid = state()
        for t in http_json('/json/list'):
            if t.get('type') == 'page':
                print('%s %s  %s  %s' % ('*' if t['id'] == tid else ' ', t['id'], t.get('title', '')[:40], t.get('url')))
    elif cmd == 'url':
        print(ev('location.href'))
    elif cmd == 'title':
        print(ev('document.title'))
    elif cmd == 'text':
        print(ev('(document.body ? document.body.innerText : "").slice(0, %d)' % int(a[1] if len(a) > 1 else 3000)))
    elif cmd == 'goto':
        page().call('Page.navigate', {'url': a[1] if '://' in a[1] or a[1].startswith('about:') else 'https://' + a[1]})
    elif cmd == 'eval':
        print(json.dumps(ev(a[1]), ensure_ascii=False, indent=1))
    elif cmd == 'click':
        if len(a) == 3:
            x, y = float(a[1]), float(a[2])
        else:
            r = ev('(function(e){if(!e)return null;e.scrollIntoView({block:"center"});var r=e.getBoundingClientRect();'
                   'return [r.left+r.width/2,r.top+r.height/2]})(document.querySelector(%s))' % json.dumps(a[1]))
            if not r:
                sys.exit('no element matches %s' % a[1])
            x, y = r
        p = page()
        for t in ('mouseMoved', 'mousePressed', 'mouseReleased'):
            p.call('Input.dispatchMouseEvent', {'type': t, 'x': x, 'y': y, 'button': 'left', 'clickCount': 1})
    elif cmd == 'type':
        page().call('Input.insertText', {'text': a[1]})
    elif cmd == 'pageshot':
        d = page().call('Page.captureScreenshot', {'format': 'png'})['data']
        open(a[1], 'wb').write(base64.b64decode(d))
    elif cmd == 'cdp':
        print(json.dumps(page().call(a[1], json.loads(a[2]) if len(a) > 2 else {}), ensure_ascii=False, indent=1))
    else:
        print(__doc__)


if __name__ == '__main__':
    main(sys.argv[1:])
