#!/usr/bin/env python3
"""Launch baccan-studio with the frame shim, sample RSS/PSS, summarise per phase.

usage: run.py LABEL PHASES [extra app args...]   (env FOCUS=1, RENDERER=vulkan|opengl)
"""
import csv, os, signal, statistics, subprocess, sys, time

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
# Work dir holding alsa.conf (null ALSA device), shim/frameshim.so and results/.
S = os.environ.get("UISTUDY_DIR", os.path.join(REPO, "build", "ui-study"))
APP = os.environ.get("BACCAN_BIN", os.path.join(REPO, "build", "release", "baccan-studio"))
label, phases, extra = sys.argv[1], sys.argv[2], sys.argv[3:]
out = f"{S}/results/{label}.csv"
os.makedirs(f"{S}/results", exist_ok=True)
cfg = f"{S}/cfg_{label}"
os.makedirs(cfg, exist_ok=True)
env = dict(os.environ)
env.update({
    "PIPEWIRE_REMOTE": "baccan-none", "PULSE_SERVER": "unix:/nonexistent", "JACK_NO_START_SERVER": "1",
    "ALSA_CONFIG_PATH": f"{S}/alsa.conf", "SDL_VIDEODRIVER": "offscreen",
    "SDL_DISPLAY_USABLE_BOUNDS": os.environ.get("BOUNDS", "0,0,1920,1080"), "VK_LOADER_DRIVERS_SELECT": "*radeon*",
    "BACCAN_CACHE_DIR": f"{S}/cache", "XDG_CONFIG_HOME": f"{S}/xdg", "XDG_CACHE_HOME": f"{S}/xdgcache",
    "XDG_DATA_HOME": f"{S}/xdgdata", "__EGL_VENDOR_LIBRARY_FILENAMES": "/usr/share/glvnd/egl_vendor.d/50_mesa.json", "__GLX_VENDOR_LIBRARY_NAME": "mesa", "DRI_PRIME": "pci-0000_c5_00_0", "LD_PRELOAD": f"{S}/shim/frameshim.so",
    "SHIM_OUT": out, "SHIM_PHASES": phases,
})
if os.environ.get("FOCUS") == "1":
    env["SHIM_FOCUS"] = "1"
args = [APP, f"--config-dir={cfg}", f"--renderer={os.environ.get('RENDERER', 'vulkan')}"] + extra
t_start = time.monotonic() * 1000
p = subprocess.Popen(args, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
mem = []
try:
    while p.poll() is None:
        try:
            rss = pss = 0
            with open(f"/proc/{p.pid}/smaps_rollup") as f:
                for line in f:
                    if line.startswith("Rss:"): rss = int(line.split()[1])
                    if line.startswith("Pss:"): pss = int(line.split()[1])
            mem.append((time.monotonic() * 1000 - t_start, rss, pss))
        except OSError:
            pass
        time.sleep(0.5)
except KeyboardInterrupt:
    pass
finally:
    if p.poll() is None:
        p.send_signal(signal.SIGKILL)  # our own child only
        p.wait()
log = p.stdout.read()
open(f"{S}/results/{label}.log", "w").write(log)
first = None
for line in log.splitlines():
    if line.startswith("SHIM first_frame_monotonic_ms="):
        first = float(line.split("=")[1]) - t_start
rows = list(csv.DictReader(open(out)))
print(f"== {label}  renderer={os.environ.get('RENDERER','vulkan')} focus={os.environ.get('FOCUS','0')}  first_frame_after={first:.0f} ms" if first else f"== {label}")
phases_seen = []
for r in rows:
    if r["phase"] not in phases_seen:
        phases_seen.append(r["phase"])
def pct(v, q):
    v = sorted(v); return v[min(len(v) - 1, int(q * len(v)))] if v else float('nan')
for ph in phases_seen:
    rs = [r for r in rows if r["phase"] == ph]
    if len(rs) < 3:
        continue
    tstart = float(rs[0]["t_ms"])
    rs = [r for r in rs if float(r["t_ms"]) - tstart >= 1000.0]  # skip the 750 ms activity window
    if len(rs) < 3:
        continue
    work = [float(r["work_ms"]) for r in rs]
    inter = [float(r["interval_ms"]) for r in rs]
    dt = float(rs[-1]["t_ms"]) - float(rs[0]["t_ms"])
    tc = float(rs[-1]["thread_cpu_ms"]) - float(rs[0]["thread_cpu_ms"])
    pc = float(rs[-1]["proc_cpu_ms"]) - float(rs[0]["proc_cpu_ms"])
    t0, t1 = float(rs[0]["t_ms"]), float(rs[-1]["t_ms"])
    print(f"  {ph:6s} frames={len(rs):5d} fps={len(rs)/dt*1000 if dt else 0:6.1f}  work med={statistics.median(work):6.2f} p95={pct(work,.95):6.2f} p99={pct(work,.99):6.2f} max={max(work):6.2f} ms"
          f"  UI CPU/frame={tc/len(rs):5.2f} ms  UI-thread CPU={tc/dt*100 if dt else 0:5.1f}%  process CPU={pc/dt*100 if dt else 0:5.1f}%")
if mem:
    print(f"  memory: peak RSS={max(m[1] for m in mem)/1024:.0f} MiB, last RSS={mem[-1][1]/1024:.0f} MiB, last PSS={mem[-1][2]/1024:.0f} MiB")
