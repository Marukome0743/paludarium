import subprocess, sys, os
emulator, loops = sys.argv[1], int(sys.argv[2])
def run(args):
    r = subprocess.run(args, stdin=subprocess.DEVNULL, capture_output=True, text=True)
    return r.returncode, r.stdout.splitlines(), r.stderr.strip()
def sides(guest, mode):
    return run(["sudo", "-n", guest, mode]), run([emulator, guest, mode])
bad = 0
# A machine that runs the task 8 ms late, and looks 33 ms late, gives the same.
plain = run(["sudo", "-n", "trial/new", "deadline-moves"])
slow = run(["sudo", "-n", "trial/new-slow", "deadline-moves"])
print("== on this Linux alone, in time and slowed:", "SAME" if plain == slow else "OTHER", plain[0], slow[0], len(plain[1]), len(slow[1]), slow[2])
bad += plain != slow
for load in (0, os.cpu_count() // 2):
    burners = [subprocess.Popen(["sh", "-c", "while :; do :; done"]) for _ in range(load)]
    for i in range(loops):
        for guest in ("trial/new",):
            for mode in ("deadline-moves", "deadline-moves-later"):
                native, ours = sides(guest, mode)
                same = native[:2] == ours[:2] and native[0] == 0
                print("SAME" if same else "OTHER", f"load={load}", i, guest, mode, native[0], ours[0],
                      len(native[1]), len(ours[1]), native[2], ours[2], native[1][-1:], flush=True)
                if not same:
                    bad += guest == "trial/new"
                    for a, b in zip(native[1], ours[1]):
                        if a != b: print("  native", a), print("  ours  ", b)
    for b in burners: b.kill()
print("bad", bad)
sys.exit(bad > 0)
