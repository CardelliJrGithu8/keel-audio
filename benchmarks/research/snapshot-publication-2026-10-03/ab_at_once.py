"""A/B at once: two builds of the same benchmark run simultaneously, each pinned to its own performance core, and
swapped between the cores every round, so the machine's load and its clock fall on both alike
(feedback-time-ab-at-once). Medians of each round's medians are compared.

usage: python ab_at_once.py <out.json> <rounds> <seconds> <name>=<A.exe>,<B.exe>[,<filter>] ...
"""
import json, os, statistics, subprocess, sys, tempfile, time

CORES = ("10", "40")  # hex affinity masks: logical processors 4 and 6, two different performance cores


def run_pair(a, b, filt, seconds, swap, tmp):
    procs = []
    outs = []
    for i, (exe, core) in enumerate(((a, CORES[1] if swap else CORES[0]), (b, CORES[0] if swap else CORES[1]))):
        out = os.path.join(tmp, f"r{i}-{time.time_ns()}.json")
        args = f'"{exe}" --no-pin --min-seconds {seconds} --json "{out}"' + (f' --filter {filt}' if filt else "")
        procs.append(subprocess.Popen(f'cmd /c start "" /b /wait /affinity {core} {args}', shell=True,
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        outs.append(out)
    for p in procs:
        p.wait()
    results = []
    for out in outs:
        data = json.load(open(out, encoding="utf-8"))
        results.append({r["name"]: (r["median_ns"], r["machine_load"]) for r in data["results"]})
    return results


def main():
    out_path, rounds, seconds = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])
    report = {}
    with tempfile.TemporaryDirectory() as tmp:
        for spec in sys.argv[4:]:
            name, files = spec.split("=", 1)
            parts = files.split(",")
            a, b = parts[0], parts[1]
            filt = parts[2] if len(parts) > 2 else ""
            per = {}
            for r in range(rounds):
                ra, rb = run_pair(a, b, filt, seconds, r % 2 == 1, tmp)
                for bench in ra:
                    if bench in rb:
                        per.setdefault(bench, {"A": [], "B": [], "load": []})
                        per[bench]["A"].append(ra[bench][0])
                        per[bench]["B"].append(rb[bench][0])
                        per[bench]["load"].append(max(ra[bench][1], rb[bench][1]))
            for bench, v in per.items():
                ma, mb = statistics.median(v["A"]), statistics.median(v["B"])
                report[bench] = {"A": v["A"], "B": v["B"], "medianA": ma, "medianB": mb,
                                 "delta_ns": ma - mb, "delta_percent": 100.0 * (ma - mb) / mb if mb else 0.0,
                                 "max_load": max(v["load"])}
                print(f"{bench:58s} A {ma:10.1f}  B {mb:10.1f}  A-B {ma - mb:+9.1f} ns ({100.0 * (ma - mb) / mb if mb else 0.0:+6.2f} %)"
                      f"  rounds A {['%.1f' % x for x in v['A']]} B {['%.1f' % x for x in v['B']]}  load<= {max(v['load']):.2f}", flush=True)
    json.dump(report, open(out_path, "w", encoding="utf-8"), indent=1)


if __name__ == "__main__":
    main()
