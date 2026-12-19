"""judge2.py <times.txt>...: the rule fixed on 2026-12-19, before this measurement, for B'.

One file is one job: one processor and one mode. In each job:

- A case's value on a layout is the log of its median time there; an arm's value is the
  list over its layouts. A difference is the difference of the means of two arms' lists,
  with Welch's standard error (SE).
- A case whose own A/A (same / old) differs by more than 2%, or has an SE over 1%, swings
  like java did: it is reported, and left out of the job's total.
- The job's total (ALL) is the mean of the other cases' values. Its A/A width w is
  |same / old| of ALL. A job whose w is over 1% is reported, and not counted.
- For new / old (both commits) and new / a (B' alone): the job is SLOWER when all of
  d ± 2.6 SE lies above +w, FASTER when all of it lies below -w, and EVEN otherwise.

Over the jobs given: B' is not adopted when 2 or more jobs are SLOWER for new / old or
new / a; it is an improvement when, short of that, 4 or more jobs are FASTER in
new / old. Otherwise neither is shown.
"""

import collections
import math
import statistics as st
import sys

Z = 2.6


def welch(a, b):
    return st.mean(b) - st.mean(a), math.sqrt(st.variance(a) / len(a) + st.variance(b) / len(b))


def job(path):
    times, bad = collections.defaultdict(list), 0
    for line in open(path):
        p = line.split()
        if p and p[0] == "time":
            times[p[1], p[2]].append(float(p[3]))
            bad += p[4] != "True"
    value = {k: math.log(st.median(v)) for k, v in times.items()}
    names = sorted({n for n, _ in times if not n.startswith("part-")})
    groups = collections.defaultdict(list)
    for layout in sorted({b for _, b in times}):
        groups[layout.split("-")[0]].append(layout)

    def arm(s, cases):
        return [sum(value[n, b] for n in cases) / len(cases) for b in groups[s]]

    print(f"{path}: layouts {dict((k, len(v)) for k, v in groups.items())}, different output {bad}")
    swinging = []
    for n in names:
        d, se = welch(arm("old", [n]), arm("same", [n]))
        if abs(d) > 0.02 or se > 0.01:
            swinging.append(n)
        print(f"   case {n:16} A/A {d:+7.2%} SE {se:.2%}{'  SWINGS: reported only' if n in swinging else ''}")
    kept = [n for n in names if n not in swinging]
    w, se_w = welch(arm("old", kept), arm("same", kept))
    w = abs(w)
    usable = w <= 0.01
    print(f"   ALL of {len(kept)} cases: A/A width {w:.2%} SE {se_w:.2%}{'' if usable else '  OVER 1%: not counted'}")
    result = {}
    for x, y in (("old", "new"), ("a", "new"), ("old", "a")):
        d, se = welch(arm(x, kept), arm(y, kept))
        low, high = d - Z * se, d + Z * se
        r = "SLOWER" if low > w else "FASTER" if high < -w else "EVEN"
        result[x, y] = r if usable else "NOT COUNTED"
        print(f"   {y} / {x}: {d:+7.2%} SE {se:.2%} [{low:+.2%}, {high:+.2%}] {r}")
        for n in names:
            d, se = welch(arm(x, [n]), arm(y, [n]))
            print(f"      {n:16} {d:+7.2%} SE {se:.2%}")
    return result


results = [job(p) for p in sys.argv[1:]]
slower = sum(r["old", "new"] == "SLOWER" or r["a", "new"] == "SLOWER" for r in results)
faster = sum(r["old", "new"] == "FASTER" for r in results)
print(f"== jobs {len(results)}: SLOWER {slower}, FASTER (new / old) {faster}")
for r in results:
    print("   " + ", ".join(f"{y}/{x} {v}" for (x, y), v in r.items()))
if slower >= 2:
    print("VERDICT: B' not adopted (2 or more jobs slower)")
elif faster >= 4:
    print("VERDICT: improvement (4 or more jobs faster)")
else:
    print("VERDICT: neither shown")
