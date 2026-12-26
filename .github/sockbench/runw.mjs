// runw.mjs <package> <guest> <limit> <relay 0|1> <args…>: prints the run's milliseconds, without loading the module.
import { readFileSync } from "node:fs";
import { createServer } from "node:http";
const [pkg, guest, limit, relayed, ...args] = process.argv.slice(2);
const { createPaludarium } = await import(pkg + "/index.mjs");
const allow = ["127.0.0.1:" + args[1]];
let relay;
if (relayed === "1") {
  const { createRelay } = await import(pkg + "/relay.mjs"), r = createRelay({ allow }), server = createServer();
  server.on("upgrade", (...a) => r.upgrade(...a)); await new Promise(f => server.listen(0, "127.0.0.1", f));
  relay = { url: `ws://127.0.0.1:${server.address().port}/` };
}
const runtime = await createPaludarium({ wasmUrl: new URL("file://" + pkg + "/paludarium.wasm") }), files = { "/g": readFileSync(guest) };
const start = performance.now();
const status = await runtime.run({ program: "/g", args: ["/g", ...args], network: { allow, ...(relay && { relay }) }, files, ...(limit !== "0" ? { limits: { memory: Number(limit) } } : {}) }).exited;
console.log((performance.now() - start).toFixed(2)); process.exit(status.kind === "exited" ? status.code : 99);
