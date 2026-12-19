"""time.py <bin directory> <minutes> <seed> <out directory>: times brotli under every binary,
in a new order each round, until no further round fits; then runs each side's binaries once
more under perf stat, and the first four layouts of a and new under perf record."""

import os
import random
import subprocess
import sys
import time

sys.path.insert(0, "/distro")
import compare

bins, minutes, seed, out = sys.argv[1], float(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
env = compare.environment("/tmp/w")
os.makedirs(env["HOME"], exist_ok=True)
table = compare.cases(compare.fixtures("/tmp/w"))
NAME = "part-brotli"
ARGV = [*table["compressors"][:-1], "cd {O} && seq 10000 > n && brotli -c n > n.br && brotli -dc n.br | cmp - n && echo brotli"]
native = compare.run(NAME, ARGV, "/tmp/w", None, env)
sides = sorted(f[:-4] for f in os.listdir(bins) if f.endswith(".bin"))


def same(got):
    return all(got[k] == native[k] for k in ("status", "stdout")) and got["status"] == 0


order = random.Random(seed)
start, longest, done = time.monotonic(), 0, 0
with open(f"{out}/times.txt", "w") as times:
    while not done or time.monotonic() - start + longest < minutes * 60:
        began = time.monotonic()
        order.shuffle(sides)
        for side in sides:
            t = time.perf_counter()
            got = compare.run(NAME, ARGV, "/tmp/w", f"{bins}/{side}", env)
            t = time.perf_counter() - t
            print("time", NAME, side, f"{t:.6f}", same(got), file=times, flush=True)
        longest, done = max(longest, time.monotonic() - began), done + 1
    print("rounds", done, file=times, flush=True)

# perf: whatever of these events the runner's PMU counts.
WANT = [
    "task-clock", "cycles", "instructions", "branches", "branch-misses",
    "L1-icache-load-misses", "iTLB-load-misses", "L1-dcache-loads", "L1-dcache-load-misses", "dTLB-load-misses",
    "stalled-cycles-frontend", "stalled-cycles-backend",
    "ic_tag_hit_miss.instruction_cache_miss", "ic_tag_hit_miss.all_instruction_cache_accesses",
    "op_cache_hit_miss.op_cache_miss", "op_cache_hit_miss.all_op_cache_accesses",
    "de_no_dispatch_per_slot.no_ops_from_frontend", "de_no_dispatch_per_slot.backend_stalls",
    "de_src_op_disp.decoder", "de_src_op_disp.op_cache",
    "ls_stlf", "ls_bad_status2.stli_other", "ls_misal_loads.ma64", "ls_misal_loads.ma4k",
    "bp_l1_tlb_fetch_hit", "bp_l1_tlb_miss_l2_tlb_miss", "bp_redirects.resync", "bp_l2_btb_correct", "bp_dyn_ind_pred",
    "ex_ret_brn_ind_misp", "ex_ret_msprd_brnch_instr_dir_msmtch", "ex_no_retire.load_not_complete",
    "l2_request_g1.cacheable_ic_read", "ic_fw32", "ic_fw32_miss",
    "machine_clears.memory_ordering", "ld_blocks.store_forward", "ld_blocks.address_alias",
    "frontend_retired.l1i_miss", "icache_data.stalls", "decode.lcp", "baclears.any", "dsb2mite_switches.penalty_cycles",
    "idq.dsb_uops", "idq.mite_uops", "idq.ms_uops",
]
ok = [e for e in WANT if subprocess.run(["perf", "stat", "-e", e, "true"], capture_output=True).returncode == 0]
print("events", " ".join(ok), flush=True)


def wrapper(path, prefix):
    with open(path, "w") as f:
        f.write("#!/bin/sh\nexec " + " ".join(prefix) + ' "$@"\n')
    os.chmod(path, 0o755)


os.makedirs("/tmp/p", exist_ok=True)
with open(f"{out}/perf.txt", "w") as perf:
    perf.write("events " + " ".join(ok) + "\n")
    for side in sorted(sides):
        csv = f"/tmp/p/{side}.csv"
        # perf stat counts the emulator and every process it starts; the wrapper keeps the
        # emulator's own arguments (the --jit of the side's wrapper).
        wrapper(f"/tmp/p/{side}", ["perf", "stat", "-x,", "-o", csv, "-e", ",".join(ok), f"{bins}/{side}"])
        got = compare.run(NAME, ARGV, "/tmp/w", f"/tmp/p/{side}", env)
        with open(csv) as f:
            for line in f:
                if line.strip() and not line.startswith("#"):
                    perf.write(f"{side},{same(got)},{line.strip()}\n")
        perf.flush()
for side in [s for arm in ("a", "new") for s in sorted(x for x in sides if x.split("-")[0] == arm)[:4]]:
    data = f"{out}/record-{side}.data"
    wrapper(f"/tmp/p/r-{side}", ["perf", "record", "-q", "-F", "1999", "-o", data, f"{bins}/{side}"])
    compare.run(NAME, ARGV, "/tmp/w", f"/tmp/p/r-{side}", env)
    with open(f"{out}/report-{side}.txt", "w") as report:
        subprocess.run(["perf", "report", "-i", data, "--stdio", "--sort", "dso,sym", "--percent-limit", "0.3"], stdout=report, stderr=subprocess.STDOUT)
        subprocess.run(["perf", "annotate", "-i", data, "--stdio", "--percent-limit", "3"], stdout=report, stderr=subprocess.DEVNULL)
    os.remove(data)
