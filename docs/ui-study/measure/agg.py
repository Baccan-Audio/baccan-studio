import csv, os, statistics, sys
R = os.path.join(os.environ.get("UISTUDY_DIR", os.path.join(os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..")), "build", "ui-study")), "results")
for prefix in sys.argv[1:]:
    runs = [f"{R}/{prefix}{i}.csv" for i in (1, 2, 3)]
    per = {}
    for path in runs:
        rows = list(csv.DictReader(open(path)))
        phases = []
        for r in rows:
            if r["phase"] not in phases:
                phases.append(r["phase"])
        for ph in phases:
            rs = [r for r in rows if r["phase"] == ph]
            t0 = float(rs[0]["t_ms"])
            rs = [r for r in rs if float(r["t_ms"]) - t0 >= 1000]
            if len(rs) < 3:
                continue
            dt = float(rs[-1]["t_ms"]) - float(rs[0]["t_ms"])
            tc = float(rs[-1]["thread_cpu_ms"]) - float(rs[0]["thread_cpu_ms"])
            pc = float(rs[-1]["proc_cpu_ms"]) - float(rs[0]["proc_cpu_ms"])
            work = sorted(float(r["work_ms"]) for r in rs)
            per.setdefault(ph, []).append((len(rs) / dt * 1000, tc / len(rs), tc / dt * 100, pc / dt * 100,
                                           work[len(work) // 2], work[int(len(work) * .99)]))
    print(f"== {prefix} (median of {len(runs)} runs; min-max in brackets)")
    for ph, v in per.items():
        def m(i):
            xs = [x[i] for x in v]
            return f"{statistics.median(xs):6.2f} [{min(xs):.2f}-{max(xs):.2f}]"
        print(f"  {ph:10s} fps {m(0)}  UIcpu/frame ms {m(1)}  UI% {m(2)}  proc% {m(3)}  work med {m(4)}  p99 {m(5)}")
