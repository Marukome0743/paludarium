"""ab.py <native|wasm> <sides> <guest> <rounds> <call:mounts...>: medians of
interleaved runs of main again (A/A) and of the change against main. The guest
times its own loop."""
import os, statistics, subprocess, sys, tempfile
how, sides, guest, rounds, rows = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4]), sys.argv[5:]
here = os.path.dirname(os.path.abspath(__file__))
sides, guest = os.path.abspath(sides), os.path.abspath(guest)
pin = ["taskset", "-c", "1"] if sys.platform == "linux" else []
def once(side, call, mounts, n):
    args = [call, mounts, str(n)]
    if how == "wasm":
        p = subprocess.run(["node", *os.environ.get("NODE_FLAGS", "").split(), here + "/run.mjs", f"{sides}/{side}", guest, "/base", *args], capture_output=True, text=True)
    else:
        with tempfile.TemporaryDirectory() as host:
            p = subprocess.run([*pin, f"{sides}/{side}", "--mount", host + ":/data", guest, "/data", *args], capture_output=True, text=True)
    if p.returncode: sys.exit(f"{side} {args}: {p.returncode} {p.stdout[-300:]} {p.stderr[-300:]}")
    return int(p.stdout) / n
bad = []
for row in rows:
    call, mounts = row.split(":")
    arms = [("main", "main"), ("same", "main"), *((s, s) for s in sorted(os.listdir(sides)) if s != "main")]
    n = 2
    while (took := once("main", call, mounts, n) * n) < 5e7: n *= 2
    n = max(1, int(n * float(os.environ.get("TOOK", "1e8")) / took))
    t = {arm: [] for arm, _ in arms}
    for r in range(rounds):
        for arm, side in arms[r % len(arms):] + arms[: r % len(arms)]: t[arm].append(once(side, call, mounts, n))
    base = statistics.median(t["main"])
    out = f"{how} {call:7} {mounts:>3} mounts {base:8.0f} ns"
    pairs = [("same", "main", 0.02), *((arm, "main", 0.05) for arm, _ in arms[2:])]
    if "both" in t: pairs.append(("both", "reuse", 0.05))
    for arm, over, limit in pairs:
        ratio = statistics.median(t[arm]) / statistics.median(t[over]) - 1
        each = sorted(a / b - 1 for a, b in zip(t[arm], t[over])); q = len(each) // 4
        name = arm if over == "main" else f"{arm}/{over}"
        out += f" | {name} {ratio:+6.1%} ({each[q]:+.1%}..{each[-1 - q]:+.1%})"
        if (abs(ratio) if arm == "same" else ratio) > limit: bad.append(f"{how} {row} {name} {ratio:+.1%}")
    print(out, flush=True)
    for arm, _ in arms: print(f"{arm:5}", *(f"{x / 1000:.0f}" for x in sorted(t[arm])), flush=True)
print("outside the limits:", ", ".join(bad) or "none")
