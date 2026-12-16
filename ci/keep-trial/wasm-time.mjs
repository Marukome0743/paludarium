// wasm-time.mjs <arms directory> <jitroot> <rounds> <seed> <jit|no-jit|both> <arm>...: times every case
// under every arm with the JIT on and off, in a new order each round. Prints
// "time <case>/<jit|no-jit> <arm>-<round> <seconds> <same output as the first run>".
import { createHash } from "node:crypto";
import { readFileSync, readdirSync, statSync } from "node:fs";
import { pathToFileURL } from "node:url";
const [arms, root, rounds, seed, mode, ...names] = process.argv.slice(2);
const LIB = "/lib/x86_64-linux-gnu";
const NEED = /^lib(c|m|crypt|z|expat|dl|pthread|pcre2-8|selinux|crypto|ffi|bz2|lzma|rt|util|acl|attr|tinfo|readline|mpfr|gmp|sigsegv|gcc_s|stdc\+\+)\.so\.[0-9.]+$/;
const files = {};
const add = (to, from) => { files[to] = new Uint8Array(readFileSync(from)); };
const tree = (dir) => {
  for (const e of readdirSync(root + "/usr" + dir)) {
    if (/^(test|tests|idlelib|__pycache__|config-.*|unicore)$/.test(e) && dir !== "/share/perl/5.40.1") continue;
    const at = `${dir}/${e}`;
    let s; try { s = statSync(root + "/usr" + at); } catch { continue; }
    if (s.isDirectory()) tree(at); else add("/usr" + at, root + "/usr" + at);
  }
};
for (const f of readdirSync(root + "/usr" + LIB)) if (NEED.test(f)) add(LIB + "/" + f, `${root}/usr${LIB}/${f}`);
add("/lib64/ld-linux-x86-64.so.2", `${root}/usr/lib64/ld-linux-x86-64.so.2`);
for (const p of ["perl", "python3.13", "gzip", "sort", "mawk", "dash"]) add("/usr/bin/" + p, root + "/usr/bin/" + p);
for (const base of ["/share/perl", "/lib/x86_64-linux-gnu/perl", "/lib/x86_64-linux-gnu/perl-base"])
  for (const d of readdirSync(root + "/usr" + base)) {
    const at = `${base}/${d}`;
    if (statSync(root + "/usr" + at).isDirectory()) tree(at); else add("/usr" + at, root + "/usr" + at);
  }
tree("/lib/python3.13");
let x = 1; const text = [];
for (let i = 0; i < 30000; i++) { x = (x * 1103515245 + 12345) % 2147483648; text.push(`${x} line ${i % 977} of the text`); }
files["/text"] = new TextEncoder().encode(text.join("\n") + "\n");
const HASH = 'my %h; $h{$_} = $_ * 2 for 1..60000; my $s = 0; $s += $h{$_} for 1..60000; print "$s\n";';
const MIX = 'my @w; for my $i (1..15000) { push @w, join("-", "w$i", $i % 7, sprintf("%05d", $i)); } ' +
  'my $n = 0; for (@w) { $n++ if /-3-0*(\\d+)$/ && $1 % 2 } my @s = sort { $a cmp $b } @w; ' +
  'sub f { my ($x) = @_; return $x < 2 ? $x : f($x-1) + f($x-2) } print "$n $s[0] ", f(20), "\\n";';
const CASES = {
  "perl-hash": ["/usr/bin/perl", "-e", HASH],
  "perl-mix": ["/usr/bin/perl", "-e", MIX],
  "perl-modules": ["/usr/bin/perl", "-e", "require Getopt::Long; require File::Temp; require Data::Dumper; print $File::Temp::VERSION, qq(\\n)"],
  "python-import": ["/usr/bin/python3.13", "-c", "import json, argparse, decimal, unittest; print(len(json.dumps(list(range(99)))))"],
  "python-loop": ["/usr/bin/python3.13", "-S", "-c", "d={}\nfor i in range(30000): d[i%997]=d.get(i%997,0)+i*i\nprint(sum(d.values()))"],
  "gzip": ["/usr/bin/gzip", "-c", "/text"],
  "sort": ["/usr/bin/sort", "/text"],
  "mawk": ["/usr/bin/mawk", "{n[$3]+=length($0)} END {s=0; for (k in n) s+=n[k]; print s}", "/text"],
  "dash-loop": ["/usr/bin/dash", "-c", "i=0; s=0; while [ $i -lt 8000 ]; do s=$(((s+i*7)%9973)); i=$((i+1)); done; echo $s"],
};
const env = { PATH: "/usr/bin", LC_ALL: "C", PYTHONDONTWRITEBYTECODE: "1", PYTHONHASHSEED: "0", PERL_HASH_SEED: "0" };
const load = {};
for (const n of names) load[n] = (await import(pathToFileURL(`${arms}/wasm-${n}/index.mjs`))).createPaludarium;
async function once(arm, argv, jit) {
  const launcher = await load[arm]({ wasmUrl: pathToFileURL(`${arms}/wasm-${arm}/paludarium.wasm`) });
  try {
    const filesystem = await launcher.createFileSystem({ files });
    const t = performance.now();
    const guest = launcher.run({ program: argv[0], args: argv, env, jit, filesystem });
    const out = new Response(guest.stdout).bytes(), err = new Response(guest.stderr).text();
    await guest.stdin.getWriter().close();
    const status = await guest.exited;
    const bytes = await out;
    const s = (performance.now() - t) / 1000;
    return { s, key: JSON.stringify(status) + createHash("sha256").update(bytes).digest("hex"), bytes, err: await err };
  } finally { await launcher.dispose(); }
}
let r = Number(seed) || 1;
const random = () => (r = (r * 48271) % 2147483647) / 2147483647;
const first = {}, todo = [];
for (const c in CASES) for (const jit of [true, false].filter((j) => mode === "both" || j === (mode === "jit"))) for (const a of names) todo.push([c, jit, a]);
for (let round = 1; round <= Number(rounds); round++) {
  for (let i = todo.length - 1; i > 0; i--) { const j = Math.floor(random() * (i + 1)); [todo[i], todo[j]] = [todo[j], todo[i]]; }
  for (const [c, jit, a] of todo) {
    const got = await once(a, CASES[c], jit);
    if (!(c in first)) { first[c] = got.key; console.error(c, got.key.slice(0, 60), new TextDecoder().decode(got.bytes.slice(0, 60)).trim(), got.err.slice(0, 300)); }
    console.log("time", `${c}/${jit ? "jit" : "no-jit"}`, `${a}-${round}`, got.s.toFixed(6), got.key === first[c] ? "True" : "False");
  }
}
