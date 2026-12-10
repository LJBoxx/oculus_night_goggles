#!/usr/bin/env python3
"""Control panel for the night-vision goggles (macOS build).

Serves a small web page on http://127.0.0.1:8765 with sliders and buttons for each eye.
Each sensor viewer (goggles_mac) listens on UDP 127.0.0.1:47100 + sensor id and answers
every command with its current state as JSON. Only this computer can reach either port.

Usage: python3 control_panel.py [--port 8765] [--no-browser]
"""
import argparse
import json
import socket
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

CONTROL_PORT_BASE = 47100
EYES = {0: "Left eye", 1: "Right eye"}
ALLOWED = {"status", "gain", "exposure", "ae", "black", "calibrate", "uncalibrate", "restart"}


def send(sensor, command):
    """Send one command to a viewer and return its state, or None if it isn't running."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.settimeout(0.3)
        try:
            s.sendto(command.encode(), ("127.0.0.1", CONTROL_PORT_BASE + sensor))
            data, _ = s.recvfrom(1024)
            return json.loads(data)
        except (OSError, ValueError):
            return None


PAGE = r"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><title>NVG control panel</title>
<meta name="viewport" content="width=device-width, initial-scale=1">
<style>
  :root { color-scheme: dark; --bg:#111417; --card:#1b2025; --line:#2c333a; --text:#e6e9ec; --dim:#8d969e; --accent:#7bd88f; --warn:#f0b35a; --bad:#ef6b6b; }
  * { box-sizing: border-box; }
  body { margin:0; font:15px/1.45 -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif; background:var(--bg); color:var(--text); }
  header { padding:18px 24px 6px; }
  h1 { font-size:18px; margin:0; font-weight:600; }
  header p { margin:4px 0 0; color:var(--dim); font-size:13px; }
  main { display:grid; grid-template-columns:repeat(auto-fit, minmax(320px, 1fr)); gap:16px; padding:16px 24px 24px; }
  section { background:var(--card); border:1px solid var(--line); border-radius:10px; padding:16px 18px; }
  h2 { font-size:16px; margin:0 0 2px; font-weight:600; }
  .status { font-size:13px; color:var(--dim); margin-bottom:14px; min-height:1.4em; }
  .dot { display:inline-block; width:8px; height:8px; border-radius:50%; margin-right:6px; background:var(--bad); vertical-align:1px; }
  .dot.on { background:var(--accent); }
  .row { margin:12px 0; }
  .row label { display:flex; justify-content:space-between; font-size:13px; color:var(--dim); margin-bottom:4px; }
  .row label b { color:var(--text); font-weight:600; font-variant-numeric:tabular-nums; }
  input[type=range] { width:100%; accent-color:var(--accent); }
  input[type=range]:disabled { opacity:.35; }
  .toggle { display:flex; align-items:center; gap:8px; font-size:14px; cursor:pointer; }
  .toggle input { width:16px; height:16px; accent-color:var(--accent); }
  .hint { font-size:12px; color:var(--dim); margin-top:2px; }
  .buttons { display:flex; flex-wrap:wrap; gap:8px; margin-top:16px; }
  button { font:inherit; font-size:13px; padding:7px 12px; border-radius:7px; border:1px solid var(--line); background:#252b31; color:var(--text); cursor:pointer; }
  button:hover { border-color:#47515b; }
  button.primary { background:#24402c; border-color:#35603f; }
  .offline { opacity:.45; pointer-events:none; }
  .calib { font-size:12px; color:var(--warn); margin-top:8px; min-height:1.2em; }
</style></head>
<body>
<header><h1>Night-vision goggles</h1>
<p>Settings apply live. Calibration: cover the sensor completely, then press Calibrate.</p></header>
<main id="eyes"></main>
<script>
const EYES = %EYES%;
const dragging = {};

function card(id, name) {
  return `<section id="eye${id}">
    <h2>${name}</h2>
    <div class="status" id="st${id}">Waiting for viewer…</div>
    <label class="toggle"><input type="checkbox" id="ae${id}"> Auto exposure</label>
    <div class="hint">Turn off to set gain and exposure by hand.</div>
    <div class="row"><label>Gain <b id="gainv${id}"></b></label><input type="range" id="gain${id}" min="8" max="255" step="1"></div>
    <div class="row"><label>Exposure (lines) <b id="exposurev${id}"></b></label><input type="range" id="exposure${id}" min="1" max="995" step="1"></div>
    <div class="row"><label>Black level <b id="blackv${id}"></b></label><input type="range" id="black${id}" min="0" max="60" step="1"></div>
    <div class="buttons">
      <button class="primary" data-cmd="calibrate">Calibrate (sensor covered)</button>
      <button data-cmd="uncalibrate">Forget calibration</button>
      <button data-cmd="restart">Restart sensor</button>
    </div>
    <div class="calib" id="cal${id}"></div>
  </section>`;
}

async function cmd(id, text) {
  const r = await fetch("/api/cmd", {method: "POST", headers: {"Content-Type": "application/json"}, body: JSON.stringify({eye: id, cmd: text})});
  const s = await r.json();
  if (s) render(id, s);
}

function render(id, s) {
  const el = document.getElementById("eye" + id);
  if (!s) {
    el.classList.add("offline");
    document.getElementById("st" + id).innerHTML = '<span class="dot"></span>Viewer not running';
    return;
  }
  el.classList.remove("offline");
  const live = s.connected ? '<span class="dot on"></span>' : '<span class="dot"></span>';
  document.getElementById("st" + id).innerHTML =
    `${live}Sensor ${s.serial} · USB ${s.usb} · ${s.fps.toFixed(0)} fps`;
  document.getElementById("ae" + id).checked = s.ae;
  for (const k of ["gain", "exposure", "black"]) {
    const input = document.getElementById(k + id);
    if (!dragging[k + id]) input.value = s[k];
    document.getElementById(k + "v" + id).textContent = dragging[k + id] ? input.value : s[k];
  }
  document.getElementById("gain" + id).disabled = s.ae;
  document.getElementById("exposure" + id).disabled = s.ae;
  document.getElementById("cal" + id).textContent = s.calibrating ? "Calibrating… keep the sensor covered" :
    (s.calibrated ? `Calibrated · ${s.hot_pixels} hot pixels filled in` : "Not calibrated");
}

function wire(id) {
  document.getElementById("ae" + id).addEventListener("change", e => cmd(id, "ae " + (e.target.checked ? 1 : 0)));
  for (const k of ["gain", "exposure", "black"]) {
    const input = document.getElementById(k + id);
    let timer = null;
    input.addEventListener("input", () => {
      dragging[k + id] = true;
      document.getElementById(k + "v" + id).textContent = input.value;
      clearTimeout(timer);
      timer = setTimeout(() => cmd(id, `${k} ${input.value}`), 60);
    });
    input.addEventListener("change", () => { dragging[k + id] = false; cmd(id, `${k} ${input.value}`); });
  }
  document.querySelectorAll(`#eye${id} button`).forEach(b => b.addEventListener("click", () => {
    const c = b.dataset.cmd;
    if (c === "uncalibrate" && !confirm("Forget this sensor's calibration?")) return;
    cmd(id, c);
  }));
}

document.getElementById("eyes").innerHTML = Object.entries(EYES).map(([id, n]) => card(id, n)).join("");
Object.keys(EYES).forEach(wire);
async function poll() {
  try {
    const all = await (await fetch("/api/status")).json();
    for (const id of Object.keys(EYES)) render(id, all[id]);
  } catch (e) {}
  setTimeout(poll, 1000);
}
poll();
</script></body></html>"""


class Handler(BaseHTTPRequestHandler):
    def _json(self, obj, code=200):
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/":
            body = PAGE.replace("%EYES%", json.dumps({str(k): v for k, v in EYES.items()})).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/api/status":
            self._json({str(k): send(k, "status") for k in EYES})
        else:
            self.send_error(404)

    def do_POST(self):
        if self.path != "/api/cmd":
            return self.send_error(404)
        try:
            req = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))))
            eye, text = int(req["eye"]), str(req["cmd"])
        except (ValueError, KeyError, TypeError):
            return self._json({"error": "bad request"}, 400)
        if eye not in EYES or text.split(" ")[0] not in ALLOWED:
            return self._json({"error": "unknown command"}, 400)
        self._json(send(eye, text))

    def log_message(self, *args):
        pass  # keep the terminal quiet


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--no-browser", action="store_true")
    args = ap.parse_args()
    server = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    url = f"http://127.0.0.1:{args.port}/"
    print(f"Control panel: {url}")
    if not args.no_browser:
        webbrowser.open(url)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
