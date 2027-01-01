// node bench.mjs <package dir> <guest> <runs> <case> <side> <args...>: after one
// warm-up run, one "time <case> <side> <seconds>" line per run; JIT=0 runs the
// interpreter. A run whose output is not the count is reported
// as DIFFERENT.
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
const [dir, guestPath, runs, name, side, ...args] = process.argv.slice(2);
const { createPaludarium } = await import(pathToFileURL(resolve(dir, "index.mjs")));
const launcher = await createPaludarium({ wasmUrl: pathToFileURL(resolve(dir, "paludarium.wasm")) });
const program = new Uint8Array(readFileSync(guestPath));
try {
  for (let round = 0; round <= Number(runs); round++) {
    const began = performance.now();
    const run = launcher.run({ program: "/bench", files: { "/bench": program }, args: ["/bench", ...args], jit: process.env.JIT !== "0", network: { allow: ["127.0.0.1"] } });
    const stdout = new Response(run.stdout).text();
    await run.stdin.getWriter().close();
    const exit = await run.exited;
    const text = (await stdout).trim();
    const seconds = (performance.now() - began) / 1000;
    if (!/^[0-9]+$/.test(text)) {
      console.log(`DIFFERENT ${name} ${side}: ${JSON.stringify(exit)} ${text}`);
      process.exitCode = 1;
      break;
    }
    if (round > 0) console.log(`time ${name} ${side} ${seconds.toFixed(3)}`);
  }
} finally {
  await launcher.dispose();
}
