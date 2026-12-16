"""wasm-judge.py <times.txt>...: paired differences per round between the arms, and the criteria's words."""
import collections, math, statistics as st, sys
t, bad = {}, 0
for k, path in enumerate(sys.argv[1:]):
    for line in open(path):
        _, c, b, s, ok = line.split(); arm, r = b.split("-"); t[c, arm, (k, r)] = math.log(float(s)); bad += ok != "True"
print("different output", bad)
for mode in [m for m in ("jit", "no-jit") if any(c.endswith("/" + m) for c, _, _ in t)]:
    cases = sorted({c for c, _, _ in t if c.endswith("/" + mode)}); noise = {}
    for x, y in (("old", "same"), ("old", "a"), ("old", "new"), ("a", "new")):
        print(f"== {mode}: {y} / {x}"); d = {}
        for c in cases: d[c] = {r: t[c, y, r] - t[c, x, r] for a, b, r in t if a == c and b == y and (c, x, r) in t}
        full = set.intersection(*[set(v) for v in d.values()]); d["ALL"] = {r: st.mean(d[c][r] for c in cases) for r in full}
        for c, v in d.items():
            v = list(v.values()); m, se = st.mean(v), st.stdev(v) / math.sqrt(len(v))
            if y == "same": noise[c] = abs(m)
            e = 2.6 * math.hypot(se, noise[c]); lim = 0.005 if c == "ALL" else 0.02
            word = "" if y == "same" else "ok" if m + e <= lim else "SLOWER" if m - e > lim else "undecided"
            print(f"   {c:22} {m:+7.2%} SE {se:.2%} [{m-e:+.2%}, {m+e:+.2%}] {word}")
