"""calls.py <rounds> <name=command>...: time of the same system calls on each side, sides shuffled in each round; the median of the ratios to `base` in the same round, and the time of one."""
import os, random, statistics as st, subprocess, sys
rounds, sides = int(sys.argv[1]), [a.split("=", 1) for a in sys.argv[2:]]
SIZES = dict(p.split("=") for p in os.environ["SIZES"].split())
t = {}
for r in range(rounds):
    for kind, n in SIZES.items():
        order = sides[:]
        random.shuffle(order)
        for name, cmd in order:
            out = subprocess.run(cmd.split() + [kind, n], capture_output=True, text=True, timeout=120, check=True).stdout
            t.setdefault((kind, name), []).append(int(out.split()[-1]))
for kind, n in SIZES.items():
    base = t[kind, "base"]
    print(f"{kind:7}base {st.median(base) / 1e4:6.0f} ms, {st.median(base) * 100 / int(n):7.0f} ns each " + " ".join(
        f"{name} {100 * (st.median(b / a for a, b in zip(base, t[kind, name])) - 1):+5.1f}%" for name, _ in sides if name != "base"), flush=True)
