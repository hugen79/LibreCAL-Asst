"""Browser GUI for the LibreCAL electronic calibration of an E5071C.

No GUI toolkit is needed: this is a stdlib http.server that serves one HTML page and a handful of JSON
endpoints. Open http://127.0.0.1:8765 locally, or bind to 0.0.0.0 and open http://<host-ip>:8765 from another
machine on the network.

The calibration itself is the verified `calibrate()` from librecal_asst.calibration; this module only adds
config, progress streaming and a browser front end styled after LibreVNA's electronic calibration dialog.
"""
from __future__ import annotations

import argparse
import json
import os
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from librecal_asst.calibration import calibrate
from librecal_asst.coeffcache import coefficient_source
from librecal_asst.e5071c.instrument import E5071C
from librecal_asst.librecal import LibreCAL, find_librecal

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


class Cancelled(Exception):
    """Raised from the logger callback when the user presses Stop."""


class App:
    """Shared state; all access goes through `lock`."""

    def __init__(self):
        self.lock = threading.RLock()
        self.config = {
            'resource': os.environ.get('LIBRECAL_ASST_RESOURCE', ''),
            'librecal': find_librecal() or 'COM5',
            'ports': '1,2,3,4',
            'points': 201,
            'ifbw': 300,
            'coefficients': os.path.join(ROOT, 'data', 'factory-cache.json'),
        }
        self.state = 'idle'          # idle | running | done | error
        self.logs = []
        self.result = None
        self.error = None
        self.stop_flag = False
        self.worker = None

    def snapshot(self):
        with self.lock:
            return {
                'state': self.state,
                'logs': list(self.logs),
                'result': self.result,
                'error': self.error,
                'config': dict(self.config),
            }

    def log(self, line):
        with self.lock:
            if self.stop_flag:
                raise Cancelled()
            self.logs.append(str(line))

    def start(self):
        with self.lock:
            if self.state == 'running':
                return False
            self.state = 'running'
            self.logs = ['Starting electronic calibration ...']
            self.result = None
            self.error = None
            self.stop_flag = False
            self.worker = threading.Thread(target=self._run, daemon=True)
            self.worker.start()
            return True

    def stop(self):
        with self.lock:
            self.stop_flag = True

    def _run(self):
        cfg = self.config
        try:
            ports = tuple(int(p) for p in str(cfg['ports']).split(','))
            source = coefficient_source(cfg['coefficients'])
            vna = E5071C(cfg['resource'], timeout=30.0)
            cal = LibreCAL.open(cfg['librecal'])
            try:
                res = calibrate(
                    vna, cal, source,
                    ports=ports,
                    points=int(cfg['points']),
                    ifbw=int(cfg['ifbw']) if cfg['ifbw'] else None,
                    log=self.log,
                )
            finally:
                vna.close()
                cal.close()

            with self.lock:
                if self.stop_flag:
                    return
                self.result = {
                    'ok': res.ok,
                    'message': res.message,
                    'readback_mismatches': res.readback_mismatches,
                    'terms': len(res.terms.terms_for_write()) if res.terms else 0,
                    'selfcheck': {k: float(v) for k, v in res.selfcheck.items()},
                    'verify': {k: [[float(m), float(x)] for m, x in v]
                               for k, v in res.verify.items()},
                }
                self.state = 'done' if res.ok else 'error'
                if not res.ok:
                    self.error = res.message
        except Cancelled:
            with self.lock:
                self.logs.append('Calibration stopped by user.')
                self.state = 'idle'
        except Exception as exc:
            with self.lock:
                self.error = f'{type(exc).__name__}: {exc}'
                self.logs.append('ERROR: ' + self.error)
                self.state = 'error'

    def reset(self):
        with self.lock:
            if self.state != 'running':
                self.state = 'idle'
                self.result = None
                self.error = None
                self.logs = []


app = App()

HTML = r'''<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>LibreCAL-Asst · E5071C</title>
<style>
  * { box-sizing:border-box; }
  body { margin:0; background:#171c22; color:#e6edf3;
         font:14px/1.5 "Segoe UI", "Microsoft YaHei", sans-serif; }
  .wrap { max-width:1080px; margin:24px auto; padding:0 16px; }
  h1 { font-size:19px; margin:0 0 16px; font-weight:600; }
  fieldset { border:1px solid #39434f; border-radius:8px; margin:0 0 16px;
             padding:14px 16px 16px; background:#222a33; }
  legend { padding:0 8px; color:#9aa7b4; font-size:13px; }
  .row { display:block; margin-bottom:10px; }
  .row label { display:inline-block; margin:0 14px 10px 0; color:#9aa7b4;
               font-size:12px; vertical-align:bottom; }
  .row label span { display:block; margin-bottom:4px; }
  input, select { background:#11161b; color:#e6edf3; border:1px solid #39434f;
                  border-radius:5px; padding:7px 9px; min-width:150px; font:inherit; }
  input:focus, select:focus { outline:none; border-color:#4c9aff; }
  input.wide { min-width:320px; }
  button { background:#2d3742; color:#e6edf3; border:1px solid #39434f;
           border-radius:5px; padding:8px 14px; cursor:pointer; font:inherit;
           margin:0 6px 6px 0; }
  button.primary { background:#4c9aff; border-color:#4c9aff; color:#fff; font-weight:600; }
  button.stop { background:#7a2b2b; border-color:#a33; color:#fff; }
  button:disabled { opacity:.45; cursor:not-allowed; }
  table { border-collapse:collapse; width:100%; }
  th, td { text-align:left; padding:6px 10px; border-bottom:1px solid #39434f; }
  th { color:#9aa7b4; font-size:12px; font-weight:500; }
  .steps td:first-child { width:44px; color:#9aa7b4; }
  .steps td { font-size:13px; }
  .badge { display:inline-block; padding:2px 9px; border-radius:12px; font-size:12px;
           border:1px solid #39434f; color:#9aa7b4; }
  .badge.running { color:#4c9aff; border-color:#4c9aff; }
  .badge.done { color:#3fb950; border-color:#3fb950; }
  .badge.error { color:#f85149; border-color:#f85149; }
  #log { background:#11161b; border:1px solid #39434f; border-radius:5px;
         padding:10px 12px; height:210px; overflow:auto; white-space:pre-wrap;
         font:12px/1.55 Consolas, "Courier New", monospace; color:#c9d5e0; }
  .grid { display:block; }
  .grid fieldset { margin-bottom:16px; }
  .kv { padding:4px 0; border-bottom:1px dashed #39434f; font-size:13px; }
  .kv span:first-child { display:inline-block; width:130px; color:#9aa7b4; }
  .mono { font-family:Consolas, monospace; }
  .ok { color:#3fb950; } .err { color:#f85149; }
  .hint { color:#9aa7b4; font-size:12px; }
</style>
</head>
<body>
<div class="wrap">
  <h1>LibreCAL-Asst · Agilent E5071C</h1>

  <fieldset>
    <legend>连接与扫描设置</legend>
    <div class="row">
      <label><span>VNA 地址</span>
        <select id="resource">
          <option value="TCPIP0::192.168.8.241::inst0::INSTR">VXI-11 · inst0</option>
          <option value="sicl://192.168.8.241:9,17">SICL-LAN · 9,17</option>
          <option value="socket://192.168.8.241:5025">裸 socket · 5025（需开 Telnet）</option>
        </select>
      </label>
      <label><span>自定义地址</span>
        <input class="wide" id="resourceCustom" placeholder="留空则使用上方选择">
      </label>
      <label><span>LibreCAL 端口</span>
        <input id="librecal" value="COM5">
      </label>
      <label><span>校准端口</span>
        <select id="ports">
          <option value="1,2">1,2（双端口）</option>
          <option value="1,2,3">1,2,3（三端口）</option>
          <option value="1,2,3,4" selected>1,2,3,4（四端口）</option>
        </select>
      </label>
      <label><span>点数</span>
        <input id="points" type="number" value="201">
      </label>
      <label><span>IFBW (Hz)</span>
        <input id="ifbw" type="number" value="300">
      </label>
    </div>
    <div class="row" style="margin-top:12px">
      <button class="primary" id="run">电子校准</button>
      <button class="stop" id="stop" disabled>停止</button>
      <button id="reset">清空</button>
      <span class="hint">标准件由 LibreCAL 自动切换；频率范围 100 kHz–8.5 GHz</span>
    </div>
  </fieldset>

  <fieldset>
    <legend>测量步骤</legend>
    <table class="steps">
      <thead><tr><th>#</th><th>标准件</th><th>连接</th><th>状态</th></tr></thead>
      <tbody id="stepsBody"></tbody>
    </table>
  </fieldset>

  <div class="grid">
    <fieldset>
      <legend>校准结果 <span class="badge" id="state">idle</span></legend>
      <div id="kv"></div>
    </fieldset>
    <fieldset>
      <legend>运行日志</legend>
      <div id="log"></div>
    </fieldset>
  </div>
</div>

<script>
function $(id) { return document.getElementById(id); }

function getJSON(path) {
  return new Promise(function (resolve) { req('GET', path, null, resolve); });
}

function req(method, path, data, cb) {
  var x = new XMLHttpRequest();
  x.open(method, path, true);
  if (method === 'POST') x.setRequestHeader('Content-Type', 'application/json');
  x.onreadystatechange = function () {
    if (x.readyState === 4 && x.status === 200) {
      try { cb(JSON.parse(x.responseText)); } catch (e) { cb(null); }
    }
  };
  x.send(method === 'POST' ? JSON.stringify(data || {}) : null);
}

let lastLogCount = 0;

function stepsFor(ports) {
  const rows = [];
  ports.forEach(p => ['OPEN','SHORT','LOAD'].forEach(s =>
    rows.push([`P${p} ${s}`, `端口 ${p} 接 ${s}`])));
  for (let a=0; a<ports.length; a++)
    for (let b=a+1; b<ports.length; b++)
      rows.push([`THRU ${ports[a]}-${ports[b]}`, `端口 ${ports[a]}↔${ports[b]} 直通`]);
  return rows;
}

function renderSteps(ports) {
  const rows = stepsFor(ports);
  $('stepsBody').innerHTML = rows.map((r,i) =>
    `<tr><td>${i+1}</td><td>${r[0]}</td><td>${r[1]}</td><td class="st">待测量</td></tr>`).join('');
}

function updateSteps() {
  const text = $('log').textContent;
  document.querySelectorAll('#stepsBody tr').forEach(tr => {
    const name = tr.children[1].textContent;
    const cell = tr.querySelector('.st');
    if (text.includes(name) && text.includes(':')) {
      cell.textContent = '已测量';
      cell.className = 'st ok';
    }
  });
}

async function loadConfig() {
  var s = await getJSON('/api/status');
  var c = s.config || {};
  if (c.librecal) $('librecal').value = c.librecal;
  if (c.ports) $('ports').value = c.ports;
  if (c.points) $('points').value = c.points;
  if (c.ifbw) $('ifbw').value = c.ifbw;
  if (c.resource) {
    // a custom address takes precedence over the presets
    var known = false;
    var opts = $('resource').options;
    for (var i = 0; i < opts.length; i++) if (opts[i].value === c.resource) known = true;
    if (known) $('resource').value = c.resource;
    else $('resourceCustom').value = c.resource;
  }
  renderSteps((($('ports').value || '1,2,3,4')).split(',').map(Number));
}

function renderResult(s) {
  const b = $('state');
  b.textContent = s.state;
  b.className = 'badge ' + (s.state === 'running' ? 'running' :
                            s.state === 'done' ? 'done' :
                            s.state === 'error' ? 'error' : '');
  $('run').disabled = s.state === 'running';
  $('stop').disabled = s.state !== 'running';

  var r = s.result;
  let html = '';
  if (s.error) html += `<div class="kv"><span>错误</span><span class="err">${s.error}</span></div>`;
  if (r) {
    html += `<div class="kv"><span>状态</span><span class="${r.ok?'ok':'err'}">${r.ok?'成功':'失败'}</span></div>`;
    html += `<div class="kv"><span>说明</span><span>${r.message||''}</span></div>`;
    html += `<div class="kv"><span>误差项数组</span><span>${r.terms}</span></div>`;
    html += `<div class="kv"><span>读回失配</span><span class="${r.readback_mismatches?'err':'ok'}">${r.readback_mismatches}</span></div>`;
    for (var pair in (r.verify||{})) {
      var vals = r.verify[pair];
      const worst = Math.max(...vals.map(v=>v[1]));
      html += `<div class="kv"><span>直通 ${pair}</span><span class="mono">最差 ${worst.toFixed(5)}</span></div>`;
    }
  }
  $('kv').innerHTML = html || '<div class="hint">尚未运行校准</div>';
}

async function poll() {
  try {
    var s = await getJSON('/api/status');
    if (s.logs.length !== lastLogCount) {
      lastLogCount = s.logs.length;
      $('log').textContent = s.logs.join('\n');
      $('log').scrollTop = $('log').scrollHeight;
      updateSteps();
    }
    renderResult(s);
  } catch (e) { /* server restarting */ }
}

function cfg() {
  return {
    resource: $('resourceCustom').value.trim() || $('resource').value,
    librecal: $('librecal').value.trim(),
    ports: $('ports').value,
    points: parseInt($('points').value),
    ifbw: parseInt($('ifbw').value),
  };
}

$('run').onclick = async () => {
  post('/api/config', cfg());
  post('/api/start');
  lastLogCount = 0;
  renderSteps(cfg().ports.split(',').map(Number));
};
$('stop').onclick  = function () { post('/api/stop'); };
$('reset').onclick = function () { post('/api/reset'); lastLogCount=0; };

$('ports').onchange = () => renderSteps($('ports').value.split(',').map(Number));
renderSteps([1,2,3,4]);
poll();
setInterval(poll, 400);
</script>
</body>
</html>'''


class Handler(BaseHTTPRequestHandler):
    def _send(self, code, body, ctype='application/json'):
        data = body.encode('utf-8') if isinstance(body, str) else body
        self.send_response(code)
        self.send_header('Content-Type', ctype + '; charset=utf-8')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path in ('/', '/index.html'):
            self._send(200, HTML, 'text/html')
        elif self.path == '/api/status':
            self._send(200, json.dumps(app.snapshot(), ensure_ascii=False))
        else:
            self._send(404, json.dumps({'error': 'not found'}))

    def do_POST(self):
        n = int(self.headers.get('Content-Length', '0'))
        raw = self.rfile.read(n) if n else b''
        try:
            data = json.loads(raw) if raw else {}
        except Exception:
            data = {}

        if self.path == '/api/config':
            with app.lock:
                app.config.update(data)
            self._send(200, json.dumps({'ok': True, 'config': app.snapshot()['config']}))
        elif self.path == '/api/start':
            ok = app.start()
            self._send(200, json.dumps({'started': ok}))
        elif self.path == '/api/stop':
            app.stop()
            self._send(200, json.dumps({'ok': True}))
        elif self.path == '/api/reset':
            app.reset()
            self._send(200, json.dumps({'ok': True}))
        else:
            self._send(404, json.dumps({'error': 'not found'}))

    def log_message(self, fmt, *args):
        # keep the console readable; calibration progress goes to the page
        pass


def main():
    ap = argparse.ArgumentParser(description='LibreCAL-Asst electronic calibration GUI for the E5071C')
    ap.add_argument('--bind', default='127.0.0.1', help='bind address; use 0.0.0.0 for network access')
    ap.add_argument('--port', type=int, default=8765, help='HTTP port')
    ap.add_argument('--vna', default='', help='initial VNA address')
    args = ap.parse_args()

    if args.vna:
        app.config['resource'] = args.vna
    url = f'http://{"127.0.0.1" if args.bind == "0.0.0.0" else args.bind}:{args.port}'
    print(f'LibreCAL-Asst: {url}')
    print(f'VNA address : {app.config["resource"] or "(set in the page)"}')
    print(f'LibreCAL    : {app.config["librecal"]}')
    if args.bind == '0.0.0.0':
        print('Bound to all interfaces — anyone on the network can operate the instruments.')
    try:
        ThreadingHTTPServer((args.bind, args.port), Handler).serve_forever()
    except KeyboardInterrupt:
        print('\nstopped')


if __name__ == '__main__':
    main()
