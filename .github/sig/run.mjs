// run.mjs <package> <guest> <args...>: prints the seconds of a second run, the
// first having compiled the module.
import { readFileSync } from "node:fs";
const [pkg, guest, ...args] = process.argv.slice(2);
const { createPaludarium } = await import(pkg + "/index.mjs");
const runtime = await createPaludarium({ wasmUrl: new URL("file://" + pkg + "/paludarium.wasm") });
const files = { "/g": new Uint8Array(readFileSync(guest)) };
for (const rounds of ["1", args.pop()]) {
  const began = performance.now();
  const status = await runtime.run({ program: "/g", args: ["/g", ...args, rounds], files }).exited;
  if (status.kind !== "exited" || status.code !== 0) { console.log(JSON.stringify(status)); process.exit(99); }
  if (rounds !== "1") console.log((performance.now() - began) / 1000);
}
await runtime.dispose();
