#!/usr/bin/env python3
"""
=============================================================================
 pc_agent.py -- PC side for the ESP32-S3-Touch-LCD-4B desk dashboard
=============================================================================
 Reads LibreHardwareMonitor, streams to the board, runs macros, and exposes
 absolute volume control.

 REPORTS: CPU, GPU0 (iGPU), GPU1 (dGPU), RAM, network up/down,
          battery + charging state, disk, volume level + mute.

-----------------------------------------------------------------------------
 DESIGN RULE, borrowed from TMOG: never report a zero that wasn't measured.
 A sensor that isn't there is null, the board draws "--", and you can tell
 "idle" apart from "not available". That matters on a hybrid-graphics laptop
 where the discrete GPU genuinely disappears when it powers down.
-----------------------------------------------------------------------------

 SETUP
   1. LibreHardwareMonitor AS ADMINISTRATOR
      Options -> Remote Web Server -> Run
   2. pip install pyserial pycaw comtypes
      (pycaw is only needed for the volume slider; everything else works
       without it, and the agent falls back to media keys automatically)

 USAGE
   python pc_agent.py                 USB serial, auto-detect
   python pc_agent.py --port COM8     explicit port
   python pc_agent.py --wifi          HTTP on 8080
   python pc_agent.py --sensors       dump all sensors
   python pc_agent.py --list          list serial ports

 PROTOCOL (board -> PC)
   ACTION:open_firefox        run a whitelisted macro
   SETVOL:75                  set master volume to 75%
=============================================================================
"""

import ctypes
import json
import os
import re
import subprocess
import sys
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

LHM_URL     = "http://localhost:8085/data.json"
LHM_TIMEOUT = 3.0
BAUD        = 115200
SEND_PERIOD = 1.0
WIFI_HOST   = "0.0.0.0"
WIFI_PORT   = 8080

# =============================================================================
# SENSOR MAPS  (tuned to the actual dump from this machine)
#
# hw       -- substrings matched against the HARDWARE node name.
#             EMPTY list = match any hardware. Used for battery and disk,
#             whose nodes are named after the model and are unguessable.
# category -- Temperatures / Load / Clocks / Data / Levels / Powers
# names    -- candidates in priority order; first hit wins.
# =============================================================================

CPU_HW  = ["ryzen", "intel core"]
GPU0_HW = ["amd radeon", "intel arc", "intel uhd", "intel iris"]   # iGPU
GPU1_HW = ["nvidia", "geforce"]                                     # dGPU

MATCHERS = {
    "cpu_temp":  {"hw": CPU_HW, "category": "Temperatures",
                  "names": ["Core (Tctl/Tdie)", "CPU Package", "Core Average"]},
    "cpu_load":  {"hw": CPU_HW, "category": "Load", "names": ["CPU Total"]},
    "cpu_clock": {"hw": CPU_HW, "category": "Clocks",
                  "names": ["Cores (Average)", "Core #1"]},

    # The 780M exposes NO "GPU Core" temperature -- only "GPU VR SoC", the
    # voltage-regulator sensor. That's why the fallback chain matters.
    "gpu0_temp": {"hw": GPU0_HW, "category": "Temperatures",
                  "names": ["GPU Core", "GPU Hot Spot", "GPU VR SoC"]},
    "gpu0_load": {"hw": GPU0_HW, "category": "Load", "names": ["GPU Core", "D3D 3D"]},
    "gpu0_vram": {"hw": GPU0_HW, "category": "Data", "names": ["GPU Memory Used"]},

    "gpu1_temp": {"hw": GPU1_HW, "category": "Temperatures",
                  "names": ["GPU Core", "GPU Hot Spot"]},
    "gpu1_load": {"hw": GPU1_HW, "category": "Load", "names": ["GPU Core", "D3D 3D"]},
    "gpu1_vram": {"hw": GPU1_HW, "category": "Data", "names": ["GPU Memory Used"]},

    # "Total Memory" = physical RAM. NOT "Virtual Memory" -- that includes the
    # pagefile and reports a misleadingly large total (39 GB vs your real 15).
    "ram_used":  {"hw": ["total memory"], "category": "Data", "names": ["Memory Used"]},
    "ram_avail": {"hw": ["total memory"], "category": "Data", "names": ["Memory Available"]},
    "ram_load":  {"hw": ["total memory"], "category": "Load", "names": ["Memory"]},

    "disk_temp": {"hw": [], "category": "Temperatures", "names": ["Composite Temperature"]},
    "disk_load": {"hw": [], "category": "Load", "names": ["Total Activity"]},

    # Charging is detected by WHICH sensor exists: LHM publishes "Charge Rate"
    # while charging and "Discharge Rate" while on battery, never both.
    "bat_level":  {"hw": [], "category": "Levels", "names": ["Charge Level"]},
    "bat_charge": {"hw": [], "category": "Powers", "names": ["Charge Rate"]},
    "bat_drain":  {"hw": [], "category": "Powers", "names": ["Discharge Rate"]},
}

# Interfaces to ignore when summing network throughput.
NET_SKIP = ["bluetooth", "local area connection", "openvpn", "vethernet",
            "virtual", "loopback"]

# =============================================================================
# VOLUME  (pycaw / Windows Core Audio)
# =============================================================================

_vol = {"iface": None, "ok": None}


def _volume_iface():
    """Lazily grab the master volume interface. Returns None if unavailable."""
    if _vol["ok"] is False:
        return None
    if _vol["iface"] is not None:
        return _vol["iface"]
    try:
        import comtypes
        from ctypes import cast, POINTER
        from comtypes import CLSCTX_ALL
        from pycaw.pycaw import AudioUtilities, IAudioEndpointVolume
        try:
            comtypes.CoInitialize()     # COM is per-thread; harmless if already done
        except Exception:
            pass
        spk = AudioUtilities.GetSpeakers()
        iface = spk.Activate(IAudioEndpointVolume._iid_, CLSCTX_ALL, None)
        _vol["iface"] = cast(iface, POINTER(IAudioEndpointVolume))
        _vol["ok"] = True
        return _vol["iface"]
    except Exception as e:
        if _vol["ok"] is None:
            print(f"  (volume control unavailable: {e})")
            print("   pip install pycaw comtypes  -- falling back to media keys")
        _vol["ok"] = False
        return None


def get_volume():
    """Returns (level 0-100 or None, muted bool or None)."""
    v = _volume_iface()
    if v is None:
        return None, None
    try:
        return round(v.GetMasterVolumeLevelScalar() * 100), bool(v.GetMute())
    except Exception:
        return None, None


def set_volume(pct):
    """
    Set master volume on a clean 0-100 integer scale.

    SetMasterVolumeLevelScalar takes 0.0-1.0 and maps 1:1 onto the position of
    the Windows volume slider, so 70 here is exactly 70 in the tray popup.
    The other option, SetMasterVolumeLevel, takes DECIBELS -- the same 0-100
    sweep would spend most of its travel in the bottom few percent of audible
    range and feel broken. Scalar is the right one.

    Perceived loudness still isn't linear in this scale; nothing can fix that,
    because it's how hearing works, not how the API works.
    """
    v = _volume_iface()
    pct = max(0, min(100, int(round(pct))))     # clamp AND round: the board
                                                # sends ints, but be strict
    if v is None:                      # no pycaw: approximate with media keys
        tap(VK["vol_up"] if pct > 50 else VK["vol_dn"], 1)
        return False
    try:
        v.SetMasterVolumeLevelScalar(pct / 100.0, None)
        if pct > 0 and v.GetMute():
            v.SetMute(0, None)         # moving the slider up implies unmute
        return True
    except Exception:
        return False


def toggle_mute():
    v = _volume_iface()
    if v is None:
        tap(VK["mute"])
        return
    try:
        v.SetMute(0 if v.GetMute() else 1, None)
    except Exception:
        pass


# =============================================================================
# MACROS
#
# SECURITY: the board sends an action NAME. Only names in this dict can run.
# Never extend this into something that executes received text -- that would
# be a remote shell sitting on your desk.
# =============================================================================

VK = {"mute": 0xAD, "vol_dn": 0xAE, "vol_up": 0xAF,
      "next": 0xB0, "prev": 0xB1, "play": 0xB3}
KEYEVENTF_KEYUP = 0x0002


def tap(vk, repeat=1):
    u = ctypes.windll.user32
    for _ in range(repeat):
        u.keybd_event(vk, 0, 0, 0)
        u.keybd_event(vk, 0, KEYEVENTF_KEYUP, 0)
        time.sleep(0.01)


def launch(t):
    os.startfile(t)


def launch_exe(*paths):
    for p in paths:
        p = os.path.expandvars(p)
        if os.path.exists(p):
            subprocess.Popen([p])
            return
    raise FileNotFoundError(f"not found: {paths}")


ACTIONS = {
    "open_whatsapp": lambda: launch("whatsapp://"),
    "open_firefox":  lambda: launch_exe(r"%ProgramFiles%\Mozilla Firefox\firefox.exe",
                                        r"%ProgramFiles(x86)%\Mozilla Firefox\firefox.exe"),
    "open_explorer": lambda: launch(os.path.expandvars(r"%USERPROFILE%")),
    "open_taskmgr":  lambda: subprocess.Popen(["taskmgr.exe"]),
    "vol_mute":      toggle_mute,
    "play_pause":    lambda: tap(VK["play"]),
    "next_track":    lambda: tap(VK["next"]),
    "prev_track":    lambda: tap(VK["prev"]),
    "lock":          lambda: ctypes.windll.user32.LockWorkStation(),
}


def run_action(name):
    fn = ACTIONS.get(name)
    if fn is None:
        return False, f"unknown action '{name}'"
    try:
        fn()
        return True, name
    except Exception as e:
        return False, f"{name} failed: {e}"


def handle_line(text):
    """Interpret one line from the board. Returns a log string or None."""
    if text.startswith("ACTION:"):
        ok, msg = run_action(text[7:].strip())
        return ("  -> " if ok else "  !! ") + msg
    if text.startswith("SETVOL:"):
        try:
            pct = int(text[7:].strip())
        except ValueError:
            return "  !! bad SETVOL"
        set_volume(pct)
        return f"  -> volume {pct}%"
    return f"  [board] {text}"


# =============================================================================
# LHM PARSING
# =============================================================================

_num_re = re.compile(r"-?[\d\s.,]+")


def to_float(text):
    if not text:
        return None
    m = _num_re.search(text.replace("\u00a0", " "))
    if not m:
        return None
    s = m.group(0).strip().replace(" ", "")
    if "." in s and "," in s:
        s = s.replace(",", "") if s.rfind(".") > s.rfind(",") \
            else s.replace(".", "").replace(",", ".")
    elif "," in s:
        s = s.replace(",", ".")
    try:
        return round(float(s), 1)
    except ValueError:
        return None


def to_kbps(text):
    """
    Normalise throughput to KB/s.
    LHM switches units as the rate changes -- '850 KB/s' one second, '1.2 MB/s'
    the next. Stripping the unit would make traffic appear to collapse 1000x.
    """
    v = to_float(text)
    if v is None:
        return None
    t = (text or "").lower()
    if "gb/s" in t:
        return round(v * 1048576, 1)
    if "mb/s" in t:
        return round(v * 1024, 1)
    if "kb/s" in t:
        return v
    return round(v / 1024, 2)          # plain B/s


def collect_sensors():
    with urllib.request.urlopen(LHM_URL, timeout=LHM_TIMEOUT) as r:
        tree = json.loads(r.read().decode("utf-8", errors="replace"))
    out = []

    def walk(node):
        text = node.get("Text", "")
        for child in node.get("Children") or []:
            kids = child.get("Children") or []
            if kids and all(not (g.get("Children") or []) for g in kids):
                for s in kids:
                    out.append((text, child.get("Text", ""),
                                s.get("Text", ""), s.get("Value", "")))
            else:
                walk(child)

    walk(tree)
    return out


def pick(sensors, spec):
    hw_keys = [h.lower() for h in spec["hw"]]
    cat = spec["category"].lower()
    for wanted in spec["names"]:
        for hw, category, name, value in sensors:
            if category.lower() != cat:
                continue
            if hw_keys and not any(k in hw.lower() for k in hw_keys):
                continue
            if name.strip().lower() == wanted.strip().lower():
                return to_float(value)
    return None


def gpu_label(sensors, hw_keys, fallback):
    for hw, _, _, _ in sensors:
        if any(k in hw.lower() for k in hw_keys):
            n = (hw.replace("NVIDIA ", "").replace(" Laptop GPU", "")
                   .replace(" Graphics", "").strip())
            return n[:16]
    return fallback


def net_totals(sensors):
    up = down = None
    for hw, cat, name, value in sensors:
        if cat.lower() != "throughput":
            continue
        low = hw.lower()
        if any(s in low for s in NET_SKIP):
            continue
        if "read rate" in name.lower() or "write rate" in name.lower():
            continue                    # that's the SSD, not a NIC
        v = to_kbps(value)
        if v is None:
            continue
        n = name.strip().lower()
        if n == "upload speed":
            up = (up or 0) + v
        elif n == "download speed":
            down = (down or 0) + v
    return (round(up, 1) if up is not None else None,
            round(down, 1) if down is not None else None)


def build_stats():
    try:
        sensors = collect_sensors()
    except Exception as e:
        return {"ok": False, "error": f"LHM unreachable: {e}"}

    v = {k: pick(sensors, spec) for k, spec in MATCHERS.items()}

    ram_total = None
    if v["ram_used"] is not None and v["ram_avail"] is not None:
        ram_total = round(v["ram_used"] + v["ram_avail"], 1)

    up, down = net_totals(sensors)
    charging = v["bat_charge"] is not None and v["bat_charge"] > 0
    level, muted = get_volume()

    return {
        "ok": True,
        "cpu":  {"t": v["cpu_temp"], "l": v["cpu_load"], "c": v["cpu_clock"]},
        "gpu0": {"n": gpu_label(sensors, GPU0_HW, None), "t": v["gpu0_temp"],
                 "l": v["gpu0_load"], "v": v["gpu0_vram"]},
        "gpu1": {"n": gpu_label(sensors, GPU1_HW, None), "t": v["gpu1_temp"],
                 "l": v["gpu1_load"], "v": v["gpu1_vram"]},
        "ram":  {"u": v["ram_used"], "t": ram_total, "l": v["ram_load"]},
        "net":  {"u": up, "d": down},
        "bat":  {"p": v["bat_level"], "c": charging,
                 "w": v["bat_charge"] if charging else v["bat_drain"]},
        "dsk":  {"t": v["disk_temp"], "l": v["disk_load"]},
        "vol":  {"p": level, "m": muted},
        # The board draws the PC's wall clock, not its own uptime, and ticks
        # it forward locally between packets so it survives a link drop. Send
        # it pre-formatted: date formatting on an MCU costs more than the ~20
        # bytes it saves, and the board has no timezone or locale to work with.
        "clk":  time.strftime("%H:%M:%S"),
        "dat":  time.strftime("%a %d %b").upper(),
    }


# =============================================================================
# USB SERIAL
# =============================================================================

LIKELY_VIDS = {0x303A, 0x1A86, 0x10C4}


def _serial_module():
    try:
        import serial
        from serial.tools import list_ports
        return serial, list_ports
    except ImportError:
        print("pyserial is not installed. Run:\n    pip install pyserial")
        sys.exit(1)


def autodetect_port():
    _, list_ports = _serial_module()
    ports = list(list_ports.comports())
    esp = [p for p in ports if p.vid == 0x303A]
    if esp:
        return esp[0].device
    known = [p for p in ports if p.vid in LIKELY_VIDS]
    if known:
        return known[0].device
    return ports[0].device if len(ports) == 1 else None


def dump_ports():
    _, list_ports = _serial_module()
    ports = list(list_ports.comports())
    if not ports:
        print("No serial ports found. Is the board plugged in?")
        return 1
    print("Serial ports:\n")
    for p in ports:
        vid = f"{p.vid:04X}" if p.vid else "----"
        pid = f"{p.pid:04X}" if p.pid else "----"
        star = "  <-- likely the board" if p.vid in LIKELY_VIDS else ""
        print(f"  {p.device:<8} {vid}:{pid}  {p.description}{star}")
    return 0


def run_serial(port):
    serial, _ = _serial_module()
    print(f"USB mode on {port}.")
    print("Close the Arduino Serial Monitor if this fails with 'Access denied'.\n")
    ser, rx, last = None, b"", 0.0
    while True:
        if ser is None:
            try:
                ser = serial.Serial(port, BAUD, timeout=0)
                time.sleep(0.3)
                ser.reset_input_buffer()
                print("Connected. Streaming. Ctrl+C to stop.\n")
            except Exception as e:
                print(f"Waiting for {port}... ({e})")
                time.sleep(2.0)
                continue
        try:
            now = time.time()
            if now - last >= SEND_PERIOD:
                last = now
                ser.write((json.dumps(build_stats(), separators=(",", ":")) + "\n").encode())
            chunk = ser.read(1024)
            if chunk:
                rx += chunk
                while b"\n" in rx:
                    raw, rx = rx.split(b"\n", 1)
                    text = raw.decode("utf-8", errors="replace").strip()
                    if text:
                        out = handle_line(text)
                        if out:
                            print(out)
            time.sleep(0.02)
        except (serial.SerialException, OSError) as e:
            print(f"Port dropped ({e}). Reconnecting...")
            try:
                ser.close()
            except Exception:
                pass
            ser, rx = None, b""
            time.sleep(1.5)


# =============================================================================
# WIFI
# =============================================================================

_cache = {"data": {"ok": False, "error": "starting"}, "lock": threading.Lock()}


def _poller():
    while True:
        d = build_stats()
        with _cache["lock"]:
            _cache["data"] = d
        time.sleep(SEND_PERIOD)


class Handler(BaseHTTPRequestHandler):
    def _send(self, obj, code=200):
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path.startswith("/stats"):
            with _cache["lock"]:
                self._send(_cache["data"])
        elif self.path.startswith("/actions"):
            self._send({"actions": sorted(ACTIONS)})
        elif self.path.startswith("/sensors"):
            try:
                self._send({"sensors": [{"hw": h, "category": c, "name": n, "value": v}
                                        for h, c, n, v in collect_sensors()]})
            except Exception as e:
                self._send({"ok": False, "error": str(e)}, 503)
        else:
            self._send({"ok": False, "error": "not found"}, 404)

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0) or 0)
        try:
            body = json.loads(self.rfile.read(n).decode())
        except Exception:
            self._send({"ok": False, "error": "bad json"}, 400)
            return
        if self.path.startswith("/volume"):
            set_volume(body.get("level", 50))
            self._send({"ok": True})
            return
        ok, msg = run_action(body.get("action", ""))
        print(("  -> " if ok else "  !! ") + msg)
        self._send({"ok": ok, "detail": msg}, 200 if ok else 400)

    def log_message(self, *a):
        pass


def local_ip():
    import socket
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    except Exception:
        return "127.0.0.1"
    finally:
        s.close()


def run_wifi():
    threading.Thread(target=_poller, daemon=True).start()
    time.sleep(1.2)
    print(f"WiFi mode. Point the ESP32 at:  http://{local_ip()}:{WIFI_PORT}\n")
    print("  Unreachable? check firewall -> VPN local access -> AP isolation\n")
    ThreadingHTTPServer((WIFI_HOST, WIFI_PORT), Handler).serve_forever()


# =============================================================================
# CLI
# =============================================================================

def dump_sensors():
    try:
        sensors = collect_sensors()
    except Exception as e:
        print(f"Could not reach LHM at {LHM_URL}\n  {e}\n")
        print("Running AS ADMINISTRATOR with Remote Web Server enabled?")
        return 1
    cur = None
    for hw, cat, name, val in sensors:
        if hw != cur:
            print(f"\n{hw}")
            cur = hw
        print(f"    [{cat:<14}] {name:<32} {val}")
    print(f"\n{len(sensors)} sensors.")
    return 0


def report(s):
    c = s["cpu"]
    print(f"CPU   {c['t']}C  {c['l']}%  {c['c']} MHz")
    for k in ("gpu0", "gpu1"):
        g = s[k]
        if g["n"] is None:
            note = "  (asleep? open something that uses it)" if k == "gpu1" else ""
            print(f"{k.upper()}  not detected{note}")
        else:
            print(f"{k.upper()}  {g['n']:<16} {g['t']}C  {g['l']}%  {g['v']} MB")
    r, n, b, v = s["ram"], s["net"], s["bat"], s["vol"]
    print(f"RAM   {r['u']}/{r['t']} GB  {r['l']}%")
    print(f"NET   up {n['u']} KB/s   down {n['d']} KB/s")
    print(f"BAT   {b['p']}%  {'charging' if b['c'] else 'on battery'}  {b['w']} W"
          if b["p"] is not None else "BAT   none")
    print(f"VOL   {v['p']}%  {'MUTED' if v['m'] else 'unmuted'}"
          if v["p"] is not None else "VOL   unavailable (pip install pycaw comtypes)")
    print()


# =============================================================================
# STARTUP INSTALLER  --  makes the whole thing plug and play
#
# Two pieces need to auto-start, and they need DIFFERENT mechanisms:
#
#   LibreHardwareMonitor needs ADMIN rights, and items in the Startup folder
#   never get elevated -- so it goes in Task Scheduler with highest privileges.
#
#   This agent does NOT need admin, so it goes in the Startup folder via a
#   .vbs launcher that runs pythonw.exe. pythonw is the windowless Python, and
#   the .vbs wrapper suppresses the console flash you'd otherwise get at logon.
# =============================================================================

TASK_NAME = "ESP32DashboardLHM"


def _startup_dir():
    return os.path.join(os.environ["APPDATA"], r"Microsoft\Windows\Start Menu\Programs\Startup")


def _vbs_path():
    return os.path.join(_startup_dir(), "esp32_pc_agent.vbs")


def _find_lhm():
    for p in [r"C:\LHM\LibreHardwareMonitor.exe",
              os.path.expandvars(r"%ProgramFiles%\LibreHardwareMonitor\LibreHardwareMonitor.exe"),
              os.path.expandvars(r"%LOCALAPPDATA%\Programs\LibreHardwareMonitor\LibreHardwareMonitor.exe")]:
        if os.path.exists(p):
            return p
    return None


def install_startup():
    script = os.path.abspath(__file__)
    pythonw = os.path.join(os.path.dirname(sys.executable), "pythonw.exe")
    if not os.path.exists(pythonw):
        pythonw = sys.executable
        print("  ! pythonw.exe not found; a console window will appear at logon")

    # ---- 1. the agent, silent, no console ----
    vbs = (
        'Set s = CreateObject("WScript.Shell")\r\n'
        f's.Run """{pythonw}"" ""{script}""", 0, False\r\n'
    )
    try:
        os.makedirs(_startup_dir(), exist_ok=True)
        with open(_vbs_path(), "w", encoding="utf-8") as f:
            f.write(vbs)
        print(f"  OK  agent will start at logon\n      {_vbs_path()}")
    except Exception as e:
        print(f"  !!  could not write startup item: {e}")
        return 1

    # ---- 2. LibreHardwareMonitor, elevated ----
    lhm = _find_lhm()
    if lhm is None:
        print("  !!  LibreHardwareMonitor.exe not found in the usual places.")
        print("      Put it in C:\\LHM and re-run, or set it to auto-start")
        print("      yourself via its own Options menu (it will prompt for UAC).")
    else:
        cmd = ["schtasks", "/Create", "/TN", TASK_NAME, "/TR", f'"{lhm}"',
               "/SC", "ONLOGON", "/RL", "HIGHEST", "/F"]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode == 0:
            print(f"  OK  LibreHardwareMonitor will start elevated at logon")
        else:
            print("  !!  Could not create the scheduled task.")
            print("      Re-run this command from an ADMIN terminal:")
            print("        python pc_agent.py --install")
            print(f"      ({r.stderr.strip() or r.stdout.strip()})")

    print("\n  In LibreHardwareMonitor, also confirm:")
    print("    Options -> Remote Web Server -> Run")
    print("    Options -> Minimize On Startup")
    print("\n  Reboot to test. Nothing to launch by hand after that.")
    return 0


def uninstall_startup():
    try:
        if os.path.exists(_vbs_path()):
            os.remove(_vbs_path())
            print("  OK  removed startup item")
        else:
            print("  --  no startup item found")
    except Exception as e:
        print(f"  !!  {e}")
    r = subprocess.run(["schtasks", "/Delete", "/TN", TASK_NAME, "/F"],
                       capture_output=True, text=True)
    print("  OK  removed scheduled task" if r.returncode == 0
          else "  --  no scheduled task found (or needs an admin terminal)")
    return 0


def main():
    argv = sys.argv[1:]
    if "--install" in argv:
        return install_startup()
    if "--uninstall" in argv:
        return uninstall_startup()
    if "--list" in argv:
        return dump_ports()
    if "--sensors" in argv:
        return dump_sensors()
    if "--actions" in argv:
        print("\n".join(sorted(ACTIONS)))
        return 0

    s = build_stats()
    if not s.get("ok"):
        print(f"WARNING: {s.get('error')}\nStarting anyway.\n")
    else:
        report(s)

    try:
        if "--wifi" in argv:
            run_wifi()
        else:
            port = None
            if "--port" in argv:
                i = argv.index("--port")
                if i + 1 < len(argv):
                    port = argv[i + 1]
            if port is None:
                port = autodetect_port()
                if port is None:
                    print("Could not identify the board's port.\n")
                    return dump_ports()
                print(f"Auto-detected {port}")
            run_serial(port)
    except KeyboardInterrupt:
        print("\nStopped.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
