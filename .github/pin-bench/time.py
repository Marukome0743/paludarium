"""Times the guest's cases in turn on each side: time.py KIND ROUNDS PLACE > times.txt

KIND is native (./n-SIDE) or wasm (pkg/SIDE, by bench.mjs, which runs once
before the run it times). Each run makes as many calls as take about 0.4 s.
"""

import subprocess
import sys
import time

SIDES = ["old", "same", "new"]
PLACE = sys.argv[3]


def run(kind: str, side: str, case: str, count: int) -> tuple[float, str]:
    """The seconds of one run, and its line for ab.py."""
    if kind == "wasm":
        command = ["node", ".github/pin-bench/bench.mjs", f"pkg/{side}", "guest", "1"]
        command += [f"{case}-{PLACE}-wasm", f"{side}-jit", case, PLACE, str(count)]
        line = subprocess.run(command, check=True, capture_output=True, text=True).stdout.strip()
        return float(line.split()[3]), line
    began = time.perf_counter()
    done = subprocess.run(
        [f"./n-{side}", "guest", case, PLACE, str(count)],
        check=True,
        capture_output=True,
        text=True,
    )
    seconds = time.perf_counter() - began
    if done.stdout.strip() != str(count):
        sys.exit(f"DIFFERENT {case} {side}: {done.stdout}")
    return seconds, f"time {case}-{PLACE}-native {side}-jit {seconds:.4f}"


def main() -> None:
    kind, rounds = sys.argv[1], int(sys.argv[2])
    counts = {}
    for case in ["open", "open-ruled", "null", "null-ruled", "version", "version-ruled", "link-fd-ruled"]:
        # More calls until they take 0.2 s beyond the start, whose own time varies.
        start, count = run(kind, "old", case, 1)[0], 500
        while (took := run(kind, "old", case, count)[0] - start) < 0.2:
            count *= 4
        each = took / count
        counts[case] = max(int(0.4 / each), 100)
        print(f"{case}: {counts[case]} calls, {each * 1e6:.2f} us each", file=sys.stderr)
    for turn in range(rounds):
        first = turn % len(SIDES)
        for case, count in counts.items():
            for side in SIDES[first:] + SIDES[:first]:
                print(run(kind, side, case, count)[1], flush=True)


main()
