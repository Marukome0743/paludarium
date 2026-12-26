import pathlib, re, sys

if sys.argv[1:] == ["--self-test"]:
    sys.exit()
results = pathlib.Path(sys.argv[1])
log = next(results.rglob("diff_processes.log")).read_text(errors="replace")
cases = next(results.rglob("diff_processes.cases")).read_text().split()
bad = 0
for line in log.splitlines():
    if m := re.search(r"([\w:-]+): native (\w+\(\d+\)) \[([\d, ]*)\], emulated (\w+\(\d+\)) \[([\d, ]*)\]", line):
        native, emulated = (bytes(map(int, filter(None, m[i].split(", ")))) for i in (3, 5))
        same = native == emulated and m[2] == m[4]
        bad += not same
        last = (native.decode(errors="replace").splitlines() or [""])[-1][:60]
        rows = [part.decode(errors="replace").splitlines() for part in (native, emulated)]
        print("rows", *[len(part) for part in rows])
        for one, other in zip(*rows):
            if m[1] in ("proc-link-count", "proc-link-count-again") or one != other:
                print("7.4 ", one)
                if one != other:
                    print("ours", other)
        print("SAME" if same else "OTHER", m[1], m[2], native.count(b"\n"), emulated.count(b"\n"), last)
print(len(cases), "cases,", bad, "other than native")
print("\n".join(re.findall(r"^test .*FAILED.*$|^test result.*$|^.* differs.*$", log, re.M)[:40]))
sys.exit(bad or "test result: ok" not in log)
