"""time.py <bin directory> <minutes> <seed> <most|postgresql> [<programs directory>]: times
every case under every binary, in a new order each round, until no further round fits."""

import os
import random
import shutil
import subprocess
import sys
import time

sys.path.insert(0, "/distro")
import compare

bins, minutes, seed, part = sys.argv[1], float(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
WANT = ["compressors", "luajit", "gcc", "sbcl", "ocaml", "java", "emacs", "parallel", "python3"]
HASH = 'my %h; $h{$_} = $_ * 2 for 1..150000; my $s = 0; $s += $h{$_} for 1..150000; print "$s\n";'
MIX = (
    'my @w; for my $i (1..40000) { push @w, join("-", "w$i", $i % 7, sprintf("%05d", $i)); } '
    "my $n = 0; for (@w) { $n++ if /-3-0*(\\d+)$/ && $1 % 2 } my @s = sort { $a cmp $b } @w; "
    "sub f { my ($x) = @_; return $x < 2 ? $x : f($x-1) + f($x-2) } "
    'print "$n $s[0] ", f(20), "\\n";'
)
env = compare.environment("/tmp/w")
os.makedirs(env["HOME"], exist_ok=True)
table = compare.cases(compare.fixtures("/tmp/w"))
if part == "postgresql":
    cases = {part: table[part]}
else:
    cases = {name: table[name] for name in WANT}
    cases |= {
        "perl-hash": ["/usr/bin/perl", "-e", HASH],
        "perl-mix": ["/usr/bin/perl", "-e", MIX],
        "perl-c": ["/usr/bin/perl", "-c", "/usr/bin/parallel"],
    }
    # The four programs of compressors one by one, for the record only: judge.py leaves out
    # what starts with "part-".
    script = table["compressors"][-1].split("; ")
    start = script[0].split(" && ")[:2]
    for step in script:
        steps = step.split(" && ")
        steps = steps[2:] if steps[:2] == start else steps
        cases["part-" + steps[-1].split()[-1]] = [*table["compressors"][:-1], " && ".join([*start, *steps])]
GUEST = ["PATH=/no-node", "HOME=/home/guest", "TMPDIR=/tmp", "NO_COLOR=1", "TERM=dumb", "LC_ALL=C", "TZ=UTC"]


def aube(side):
    """`aube install`, then again with the lock file it wrote: seconds and what they left."""
    shutil.rmtree("/tmp/aube", ignore_errors=True)
    shutil.copytree(sys.argv[5] + "/fixtures", "/tmp/aube", symlinks=True)
    app, out = "/tmp/aube/app", {}
    for name, args in {"aube-install": [], "aube-frozen": ["--frozen-lockfile"]}.items():
        shutil.rmtree(app + "/node_modules", ignore_errors=True)
        argv = [f"{bins}/{side}", *(a for e in GUEST for a in ("--env", e))]
        argv += ["--mount", app + ":/", "--mount", "/tmp/aube/outside:/outside", sys.argv[5] + "/aube", "install", *args]
        t = time.perf_counter()
        status = subprocess.run(argv, cwd=app, capture_output=True, timeout=600, check=False).returncode
        t = time.perf_counter() - t
        left = sorted(os.path.join(d, f) for d, _, files in os.walk(app + "/node_modules") for f in files)
        out[name] = (t, (status, [f for f in left if ".aube-state" not in f]))
    return out


native = {name: compare.run(name, argv, "/tmp/w", None, env) for name, argv in cases.items()}
sides = sorted(f[:-4] for f in os.listdir(bins) if f.endswith(".bin"))
left = {}
order = random.Random(seed)
start, longest, done = time.monotonic(), 0, 0
while not done or time.monotonic() - start + longest < minutes * 60:
    began = time.monotonic()
    order.shuffle(sides)
    for side in sides:
        for name, argv in cases.items():
            t = time.perf_counter()
            got = compare.run(name, argv, "/tmp/w", f"{bins}/{side}", env)
            t = time.perf_counter() - t
            same = all(got[k] == native[name][k] for k in ("status", "stdout")) and got["status"] == 0
            print("time", name, side, f"{t:.6f}", same, flush=True)
        if part != "postgresql":
            for name, (t, after) in aube(side).items():
                same = after == left.setdefault(name, after) and after[0] == 0 and len(after[1]) > 0
                print("time", name, side, f"{t:.6f}", same, flush=True)
    longest, done = max(longest, time.monotonic() - began), done + 1
print("rounds", done)
