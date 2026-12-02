#!/usr/bin/env python3
"""Symbolise the shim's main-thread samples and print inclusive buckets per phase."""
import collections, os, subprocess, sys

prof = sys.argv[1]
EXE = os.environ.get("BACCAN_BIN", os.path.join(os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..")), "build", "release", "baccan-studio"))
maps, samples = [], []
for line in open(prof):
    if line.startswith("M "):
        parts = line[2:].split()
        if len(parts) >= 6:
            lo, hi = (int(x, 16) for x in parts[0].split("-"))
            maps.append((lo, hi, int(parts[2], 16), parts[5]))
    elif line.startswith("S "):
        parts = line[2:].split()
        samples.append((parts[0], [int(x, 16) for x in parts[1:]]))

def locate(a):
    for lo, hi, off, path in maps:
        if lo <= a < hi:
            return path, a - lo + off
    return "?", a

exe_offs = set()
for _, st in samples:
    for a in st:
        p, o = locate(a)
        if p == EXE:
            exe_offs.add(o)
exe_offs = sorted(exe_offs)
names = {}
if exe_offs:
    r = subprocess.run(["addr2line", "-f", "-C", "-e", EXE] + [hex(o - 1) for o in exe_offs],
                       capture_output=True, text=True)
    out = r.stdout.splitlines()
    for i, o in enumerate(exe_offs):
        names[o] = out[2 * i] if 2 * i < len(out) else "?"

def frames(st):
    res = []
    for a in st:
        p, o = locate(a)
        if p == EXE:
            res.append(names.get(o, "?"))
        else:
            res.append("[" + p.rsplit("/", 1)[-1] + "]")
    return res

BUCKETS = [  # first matching (outermost-first search is wrong; we search innermost-first for leaf, all for inclusive)
    ("TimelineView", "ui::TimelineView::"),
    ("MixerView", "ui::MixerView::"),
    ("PianoRollView", "ui::PianoRollView::"),
    ("BrowserPanel", "ui::BrowserPanel::"),
    ("DevicePanel", "ui::DevicePanel::"),
    ("TransportBar", "ui::TransportBar::"),
    ("LoudnessPanel", "ui::LoudnessPanel::"),
    ("CommandBus", "core::CommandBus::"),
    ("AudioEngine::sync_from_project", "AudioEngine::sync_from_project"),
    ("pump_master_analysis (meters on UI thread)", "pump_master_analysis"),
    ("ProjectModel", "core::ProjectModel::"),
    ("ImGui::Render (draw-list finalise)", "ImGui::Render"),
    ("ImGui::NewFrame", "ImGui::NewFrame"),
    ("ImGui::EndFrame / docking", "ImGui::EndFrame"),
    ("Renderer (Vulkan/GL submit)", "Renderer::render_main"),
    ("ImGui_ImplVulkan", "ImGui_ImplVulkan"),
    ("ImGui_ImplOpenGL3", "ImGui_ImplOpenGL3"),
    ("draw_frame total", "AppShell::Impl::draw_frame"),
    ("render total", "AppShell::Impl::render"),
]
LEAF = [
    ("ImDrawList / text / font", ("ImDrawList::", "ImFont", "ImGui::RenderText", "ImTextCount", "ImFontAtlas")),
    ("ImGui core (other)", ("ImGui::", "Im")),
    ("GPU driver / Vulkan", ("[libvulkan", "[libvulkan_radeon", "[libGL", "[libgallium", "[libdrm", "[radeonsi")),
    ("libc / malloc", ("[libc", "[ld-linux", "[libstdc++", "[libm")),
    ("SDL", ("[libSDL3",)),
    ("baccan code", ("baccan::",)),
]
phases = collections.OrderedDict()
for ph, st in samples:
    phases.setdefault(ph, []).append(frames(st))
for ph, lst in phases.items():
    n = len(lst)
    print(f"== phase {ph}: {n} samples (1 sample = 1 ms main-thread CPU)")
    inc = collections.Counter()
    for fr in lst:
        seen = set()
        for label, key in BUCKETS:
            if any(key in f for f in fr):
                seen.add(label)
        inc.update(seen)
    for label, _ in BUCKETS:
        if inc[label]:
            print(f"   incl {label:38s} {100 * inc[label] / n:5.1f}%")
    leaf = collections.Counter()
    for fr in lst:
        f0 = fr[0] if fr else "?"
        # skip the signal trampoline frames
        for f in fr:
            if "on_prof" in f or "frameshim" in f or f.startswith("[libc") and fr.index(f) < 2:
                continue
            f0 = f
            break
        lab = "other"
        for label, keys in LEAF:
            if any(f0.startswith(k) or k in f0 for k in keys):
                lab = label
                break
        leaf[lab] += 1
    print("   self time by kind: " + ", ".join(f"{k} {100 * v / n:.0f}%" for k, v in leaf.most_common()))
    top = collections.Counter()
    for fr in lst:
        for f in fr:
            if "frameshim" in f or "on_prof" in f:
                continue
            top[f] += 1
            break
    print("   top self: " + "; ".join(f"{k[:60]} {100 * v / n:.0f}%" for k, v in top.most_common(8)))

for ph in sys.argv[2:]:
    lst = phases.get(ph, [])
    n = len(lst)
    inc = collections.Counter()
    selfc = collections.Counter()
    for fr in lst:
        fr2 = [f for f in fr if "frameshim" not in f]
        if fr2 and fr2[0].startswith("[libc"):
            fr2 = fr2[1:]
        inc.update(set(fr2))
        if fr2:
            selfc[fr2[0]] += 1
    print(f"--- {ph}: top inclusive")
    for k, v in inc.most_common(45):
        print(f"   {100 * v / n:5.1f}%  {k[:150]}")
    print(f"--- {ph}: top self")
    for k, v in selfc.most_common(20):
        print(f"   {100 * v / n:5.1f}%  {k[:150]}")
