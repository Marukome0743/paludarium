"""judge.py <mode> <times.txt>...: the differences between the sides (old, same, a, new), from
logs of one mode and one processor model, and what the criteria written before say of them."""

import collections
import math
import statistics as st
import sys


def welch(a, b):
    return st.mean(b) - st.mean(a), math.sqrt(st.variance(a) / len(a) + st.variance(b) / len(b))


def machine(path):
    times, bad = collections.defaultdict(list), 0
    for line in open(path):
        p = line.split()
        if p and p[0] == "time":
            times[p[1], p[2]].append(float(p[3]))
            bad += p[4] != "True"
    value = {k: math.log(st.median(v)) for k, v in times.items()}
    names = sorted({n for n, _ in times if not n.startswith("part-")})
    parts = sorted({n for n, _ in times if n.startswith("part-")})
    groups = collections.defaultdict(list)
    for layout in sorted({b for _, b in times}):
        groups[layout.split("-")[0]].append(layout)
    print(f"{path}: {dict((k, len(v)) for k, v in groups.items())}, different output {bad}")
    for x, y in PAIRS[1:]:
        for n in parts:
            d, se = welch(*[[value[n, b] for b in groups[s]] for s in (x, y)])
            print(f"   record only, {y} / {x}: {n:16} {d:+7.2%} SE {se:.2%}")
    out = {}
    for x, y in PAIRS:
        for n in names:
            out[x, y, n] = welch(*[[value[n, b] for b in groups[s]] for s in (x, y)])
        # The overall difference of one job's cases; jobs with other cases are joined below.
        for s in (x, y):
            groups[s, "ALL"] = [sum(value[n, b] for n in names) for b in groups[s]]
        out[x, y, "ALL"] = welch(groups[x, "ALL"], groups[y, "ALL"])
    return tuple(names), out, bad


PAIRS = [("old", "same"), ("old", "a"), ("old", "new"), ("a", "new")]
mode, runs = sys.argv[1], [machine(p) for p in sys.argv[2:]]
by_cases = collections.defaultdict(list)
for names, out, _ in runs:
    by_cases[names].append(out)
found, count = {}, sum(len(n) for n in by_cases)
for pair in PAIRS:
    total = [0.0, 0.0]
    for names, outs in by_cases.items():
        for n in (*names, "ALL"):
            w = [1 / max(o[(*pair, n)][1], 1e-9) ** 2 for o in outs]
            d, se = sum(x * o[(*pair, n)][0] for x, o in zip(w, outs)) / sum(w), 1 / math.sqrt(sum(w))
            if n == "ALL":
                total[0] += d
                total[1] += se**2
            else:
                found[(*pair, n)] = d, se
    found[(*pair, "ALL")] = total[0] / count, math.sqrt(total[1]) / count


def verdict(interval, limit, good):
    """`good` when all of the interval is at most the limit."""
    low, high = interval
    return good if high <= limit else "not " + good if low > limit else "UNDECIDED"


cases = sorted(n for names in by_cases for n in names)
for x, y in PAIRS:
    print(f"== {mode}: {y} / {x}")
    for n in (*cases, "ALL"):
        d, se = found[x, y, n]
        noise = abs(found["old", "same", n][0])
        e = 2.6 * math.hypot(se, noise)
        span, notes = (d - e, d + e), []
        if y == "same":
            notes = ["A/A BEYOND"] if (abs(d) > 0.005 if n == "ALL" else abs(d) > 0.02 and abs(d) > 2.6 * se) else []
        elif n == "ALL":
            limit = -0.01 if x == "a" else -0.05 if mode == "jit" else 0.005
            notes = [verdict(span, limit, f"passes {limit:+.1%}")]
        else:
            notes = [verdict(span, 0.02, "no slower"), verdict(span, -0.05, "faster by 5%")]
        if se > (0.005 if n == "ALL" else 0.01):
            notes.append("IMPRECISE")
        print(f"   {n:14} {d:+7.2%} SE {se:.2%} [{span[0]:+.2%}, {span[1]:+.2%}] {'; '.join(notes)}")
