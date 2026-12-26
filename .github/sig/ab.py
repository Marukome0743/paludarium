"""ab.py <native|wasm> <folder of main and new> <guest> <rounds> <rows...>:
medians of interleaved runs of the change (new) and of main again (A/A)
against main, for each row, a call:where:bytes."""
import os, statistics, subprocess, sys, time
how, sides, guest, rounds, calls = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4]), sys.argv[5:]
here = os.path.dirname(os.path.abspath(__file__))
sides, guest = os.path.abspath(sides), os.path.abspath(guest)
ARMS = [("main", "main"), ("same", "main"), ("new", "new")]
def once(side, call, n):
    args = [call, str(n)]
    if how == "wasm":
        p = subprocess.run(["node", here + "/run.mjs", f"{sides}/{side}", guest, *args], capture_output=True, text=True)
        if p.returncode: sys.exit(f"{side} {args}: {p.returncode} {p.stdout[-300:]} {p.stderr[-300:]}")
        return float(p.stdout)
    began = time.perf_counter()
    p = subprocess.run([f"{sides}/{side}", guest, *args], capture_output=True)
    took = time.perf_counter() - began
    if p.returncode: sys.exit(f"{side} {args}: {p.returncode} {p.stderr[-300:]}")
    return took
bad = []
for call in calls:
    n = 2000
    while (took := once("main", call, n)) < 0.15: n *= 2
    n = int(n * 0.4 / took)
    t = {arm: [] for arm, _ in ARMS}
    for r in range(rounds):
        for arm, side in ARMS[r % 3:] + ARMS[: r % 3]: t[arm].append(once(side, call, n))
    base = statistics.median(t["main"])
    row = f"{how} {call:7} {base / n * 1e9:7.0f} ns a round"
    for arm, limit in (("same", 0.02), ("new", 0.05)):
        ratio = statistics.median(t[arm]) / base - 1
        each = sorted(a / b - 1 for a, b in zip(t[arm], t["main"])); q = len(each) // 4
        row += f" | {arm} {ratio:+6.1%} (middle half {each[q]:+.1%}..{each[-1 - q]:+.1%})"
        if (abs(ratio) if arm == "same" else ratio) > limit: bad.append(f"{how} {call} {arm} {ratio:+.1%}")
    print(row, flush=True)
print("outside the limits:", ", ".join(bad) or "none")
