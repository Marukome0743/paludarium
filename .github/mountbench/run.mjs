// run.mjs <package> <guest> <args...>: prints what a second run printed, the
// first having compiled the module.
import { readFileSync } from "node:fs";
// Kept to tell how large the guest's memory grew.
let memory;
const { Memory } = WebAssembly;
WebAssembly.Memory = class extends Memory { constructor(o) { super(o); if (o.shared) memory = this; } };
const [pkg, guest, ...args] = process.argv.slice(2);
const { createPaludarium } = await import(pkg + "/index.mjs");
const runtime = await createPaludarium({ wasmUrl: new URL("file://" + pkg + "/paludarium.wasm") });
const files = { "/g": new Uint8Array(readFileSync(guest)) };
// Small files kept for the whole run, which move what is allocated after them.
for (let i = 0; i < Number(process.env.PAD ?? 0); i++) files[`/p${i}`] = new Uint8Array(24 + 8 * i);
for (const rounds of ["1", args.pop()]) {
  const ran = runtime.run({ program: "/g", args: ["/g", ...args, rounds], files });
  const [text, status] = await Promise.all([new Response(ran.stdout).text(), ran.exited]);
  if (status.kind !== "exited" || status.code !== 0) { console.log(JSON.stringify(status)); process.exit(99); }
  if (rounds !== "1") console.log(text);
}
console.error(`memory ${memory?.buffer.byteLength}`);
await runtime.dispose();
