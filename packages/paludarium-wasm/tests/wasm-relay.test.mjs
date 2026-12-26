// The guest's network through the WebSocket relay (docs/guide/relay.md), as a
// browser has it, run here on Node.js: the guests of wasm-network.test.mjs
// reach a server through relay.mjs, and the relay's own allow list, tickets
// and window are checked with a WebSocket of its own.
import test from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { connect, createServer } from "node:net";
import { request, createServer as createHttpServer } from "node:http";
import { createPaludarium } from "../index.mjs";
import { LIMITED_WINDOW, PROTOCOL, WINDOW, canonicalIp } from "../relay-protocol.mjs";
import { parseRule, reachable, startRelay } from "../relay.mjs";
import { DNS, SENDER, TCP, data, elf, hex, query } from "./wasm-network-guests.mjs";

async function run(runtime, program, network, limits) {
  const guest = runtime.run({ program: "/guest", files: { "/guest": program }, network, ...(limits && { limits }) });
  const chunks = [];
  for await (const chunk of guest.stdout) chunks.push(chunk);
  const stdout = new Uint8Array(chunks.reduce((size, chunk) => size + chunk.length, 0));
  chunks.reduce((at, chunk) => { stdout.set(chunk, at); return at + chunk.length; }, 0);
  return { status: await guest.exited, stdout };
}
/** A TCP server on 127.0.0.1 that answers each connection with `handler`. */
async function server(t, handler) {
  const listener = createServer(handler);
  await new Promise(resolve => listener.listen(0, "127.0.0.1", resolve));
  t.after(() => listener.close());
  return listener.address().port;
}
async function relay(t, options) {
  const started = await startRelay({ host: "127.0.0.1", port: 0, ...options });
  t.after(() => started.close());
  return started;
}
async function launcher(t) {
  const runtime = await createPaludarium({ wasmUrl: new URL("../paludarium.wasm", import.meta.url) });
  t.after(() => runtime.dispose());
  return runtime;
}
/** The TCP guest, sending `text` to 127.0.0.1:`port`. */
function tcpGuest(port, text = "ehello") {
  const bytes = data(port);
  bytes.set(new TextEncoder().encode(text), 16);
  return elf(hex(TCP), bytes);
}
/** Echoes what follows the first byte, until the end of input. */
const echo = socket => {
  let first = true;
  socket.on("data", chunk => { socket.write(first ? chunk.subarray(1) : chunk); first = false; });
  socket.on("end", () => socket.end());
};
/** A WebSocket to the relay, with its messages queued for `next()`, which gives undefined after `timeout` ms. */
async function client(url, protocols) {
  const ws = new WebSocket(url, protocols);
  ws.binaryType = "arraybuffer";
  const queue = [], waiting = [];
  const push = item => { const wake = waiting.shift(); if (wake) wake(item); else queue.push(item); };
  ws.addEventListener("message", event => push(typeof event.data === "string" ? JSON.parse(event.data) : new Uint8Array(event.data)));
  ws.addEventListener("close", event => push({ closed: event.code }));
  await new Promise((resolve, reject) => { ws.addEventListener("open", resolve); ws.addEventListener("error", reject); });
  const next = timeout => {
    if (queue.length) return Promise.resolve(queue.shift());
    return new Promise(resolve => {
      const wake = item => { clearTimeout(timer); resolve(item); };
      const timer = timeout === undefined ? undefined : setTimeout(() => { waiting.splice(waiting.indexOf(wake), 1); resolve(undefined); }, timeout);
      waiting.push(wake);
    });
  };
  return { ws, next, send: value => ws.send(typeof value === "object" && !(value instanceof Uint8Array) ? JSON.stringify(value) : value) };
}

/**
 * A relay without a peer, whose frames the test sees: it sends the client all that its window and credit allow
 * (`sent` counts it, and `ahead` what went before the guest's end), and credits what it gets only with `credits`.
 * An `old` one knows no `window`: it sends WINDOW ahead, whatever it was asked for.
 */
async function bareRelay(t, { download, credits, old }) {
  const seen = { sent: 0, ahead: 0, received: 0, window: undefined };
  const listener = createHttpServer();
  listener.on("upgrade", (request, socket) => {
    const accept = createHash("sha1").update(request.headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
    const chosen = request.headers["sec-websocket-protocol"] ? `Sec-WebSocket-Protocol: ${PROTOCOL}\r\n` : "";
    socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n${chosen}\r\n`);
    const send = (opcode, payload) => {
      const header = Buffer.from([0x80 | opcode, 126, payload.length >> 8, payload.length & 255]);
      socket.write(Buffer.concat([payload.length < 126 ? Buffer.from([0x80 | opcode, payload.length]) : header, payload]));
    };
    let room = 0, bytes = Buffer.alloc(0);
    const fill = () => { while (download && room > 0) { const n = Math.min(room, 1000); room -= n; seen.sent += n; send(2, Buffer.alloc(n)); } };
    socket.on("error", () => {});
    socket.on("data", chunk => {
      bytes = Buffer.concat([bytes, chunk]);
      for (;;) {
        if (bytes.length < 8) return;
        let length = bytes[1] & 127, at = 2;
        if (length === 126) { length = bytes.readUInt16BE(2); at = 4; } else if (length === 127) { length = Number(bytes.readBigUInt64BE(2)); at = 10; }
        if (bytes.length < at + 4 + length) return;
        const opcode = bytes[0] & 15, mask = bytes.subarray(at, at + 4), payload = Buffer.from(bytes.subarray(at + 4, at + 4 + length)).map((byte, i) => byte ^ mask[i & 3]);
        bytes = bytes.subarray(at + 4 + length);
        if (opcode === 8) { socket.end(); return; }
        if (opcode === 2) { seen.received += payload.length; if (credits) send(1, Buffer.from(JSON.stringify({ op: "credit", bytes: payload.length }))); continue; }
        const message = JSON.parse(payload.toString());
        if (message.op === "open") { seen.window = message.window; room = old ? WINDOW : message.window ?? WINDOW; send(1, Buffer.from(JSON.stringify({ op: "connected", local: "127.0.0.1:1" }))); }
        if (message.op === "end") seen.ahead = seen.sent;
        if (message.op === "credit") room += message.bytes;
        fill();
      }
    });
  });
  await new Promise(resolve => listener.listen(0, "127.0.0.1", resolve));
  t.after(() => { listener.closeAllConnections(); listener.close(); });
  return { url: `ws://127.0.0.1:${listener.address().port}/`, seen };
}
/** The least memory `program` runs in to its end, through `attempt(bytes)`. */
async function leastMemory(attempt) {
  for (let pages = 1; pages < 256; pages++) {
    try { if ((await attempt(pages * 4096)).status.kind === "exited") return pages * 4096; } catch (error) { assert.equal(error.kind, "invalid-program"); }
  }
  assert.fail("the guest never ran");
}

test("what a relay has not credited counts against limits.memory", async (t) => {
  const runtime = await launcher(t), program = elf(hex(SENDER), data(9)), allow = ["127.0.0.1:9"];
  const least = async credits => {
    const { url } = await bareRelay(t, { credits });
    return leastMemory(memory => run(runtime, program, { allow, relay: { url } }, { memory }));
  };
  // The guest sends 100 pieces of 1000 bytes: a relay that writes them on lets it go on in little memory.
  const credited = await least(true), kept = await least(false);
  assert.ok(credited < 64 * 1024, `${credited}`);
  assert.ok(kept >= 100_000 && kept < 100_000 + 64 * 1024, `${kept}`);
});

test("a relay sends no more than counts against limits.memory", async (t) => {
  // The guest reads nothing, and sends 0 bytes at a time (mov $0, %edx): so it stays, with the limit full.
  const runtime = await launcher(t), program = elf(hex(SENDER.replace("bae8030000", "ba00000000")), data(9)), allow = ["127.0.0.1:9"];
  const { url, seen } = await bareRelay(t, { download: true, credits: true });
  // Up to the limit, 16 KiB past it, and as much once the guest closed, before its end.
  for (const memory of [64 * 1024, 128 * 1024]) {
    seen.sent = 0;
    assert.deepEqual((await run(runtime, program, { allow, relay: { url } }, { memory })).status, { kind: "exited", code: 0 });
    assert.equal(seen.window, LIMITED_WINDOW);
    assert.ok(seen.ahead >= LIMITED_WINDOW && seen.ahead <= memory + 2 * LIMITED_WINDOW, `${memory}: ${seen.ahead}`);
  }
  // One from before windows sends its own ahead all the same; the guest takes it, and asks for no more.
  const old = await bareRelay(t, { download: true, credits: true, old: true });
  assert.deepEqual((await run(runtime, program, { allow, relay: { url: old.url } }, { memory: 64 * 1024 })).status, { kind: "exited", code: 0 });
  assert.equal(old.seen.ahead, WINDOW);
  // Without a limit it sends its whole window ahead, and the buffer takes that.
  seen.sent = 0;
  assert.deepEqual((await run(runtime, program, { allow, relay: { url } })).status, { kind: "exited", code: 0 });
  assert.equal(seen.window, undefined);
  assert.ok(seen.ahead >= WINDOW, `${seen.ahead}`);
});

test("a guest that sends without a pause has only what waits counted", async (t) => {
  // SENDER 2000 times (mov $2000, %ebx) 64 KiB (mov $65536, %edx) with no sleep (nop for its syscall): far more than
  // the limit, which a full send buffer fits in.
  const port = await server(t, socket => { socket.on("error", () => {}); socket.resume(); });
  const allow = [`127.0.0.1:${port}`], { url } = await relay(t, { allow }), runtime = await launcher(t);
  const program = elf(hex(SENDER.replace("bb64000000", "bbd0070000").replace("bae8030000", "ba00000100").replace("31f60f05", "31f69090")), Buffer.concat([data(port), Buffer.alloc(65536)]));
  await Promise.all([{ allow }, { allow, relay: { url } }].map(async network => {
    assert.deepEqual((await run(runtime, program, network, { memory: 1 << 20 })).status, { kind: "exited", code: 0 }, network.relay ? "relay" : "direct");
  }));
});

test("a guest that only sends hears of a reset behind bytes it does not read", async (t) => {
  // More than the receive buffer holds, then a reset once the guest sent something: SENDER exits with the errno of its send.
  // It sends 1000 times (mov $1000, %ebx): with its window full, macOS takes 200 ms to tell of the reset, and tells
  // a sender of it as EPIPE: SIGPIPE.
  const port = await server(t, socket => { socket.on("error", () => {}); socket.write(new Uint8Array(1_000_000)); socket.once("data", () => socket.resetAndDestroy()); });
  const allow = [`127.0.0.1:${port}`], { url } = await relay(t, { allow }), runtime = await launcher(t), program = elf(hex(SENDER.replace("bb64000000", "bbe8030000")), data(port));
  for (const network of [{ allow }, { allow, relay: { url } }]) for (const memory of [1 << 30, undefined]) {
    const { status } = await run(runtime, program, network, memory && { memory });
    assert.ok(status.code === 104 || status.signal === 13, `${JSON.stringify(status)} ${network.relay ? "relay" : "direct"} ${memory}`);
  }
});

test("a long reply comes through the relay whole under limits.memory", async (t) => {
  const reply = Uint8Array.from({ length: 300_000 }, (_, i) => i % 251);
  const port = await server(t, socket => { socket.on("error", () => {}); socket.resume(); socket.on("end", () => socket.end(reply)); });
  const { url } = await relay(t, { allow: [`127.0.0.1:${port}`] });
  const runtime = await launcher(t), network = { allow: [`127.0.0.1:${port}`], relay: { url } };
  // The page it reads into is its own before anything comes (movb $0, 0x402020).
  const program = elf(hex(`c604252020400000${TCP}`), data(port));
  const least = await leastMemory(memory => run(runtime, program, network, { memory }));
  for (const memory of [least, least + 16 * 1024, 1 << 30]) {
    const { status, stdout } = await run(runtime, program, network, { memory });
    assert.deepEqual(status, { kind: "exited", code: 0 }, `${memory}`);
    assert.ok(Buffer.from(stdout).equals(Buffer.from(reply)), `${memory}: ${stdout.length} bytes`);
  }
});

test("a guest reaches through the relay what both allow lists name", async (t) => {
  const port = await server(t, echo), other = await server(t, echo);
  const { url } = await relay(t, { allow: [`127.0.0.1:${port}`] });
  const runtime = await launcher(t);
  const reached = await run(runtime, tcpGuest(port), { allow: [`127.0.0.1:${port}`], relay: { url } });
  assert.deepEqual(reached.status, { kind: "exited", code: 0 });
  assert.equal(new TextDecoder().decode(reached.stdout), "hello");
  // The kernel's allow list has the last word (a loopback port it does not
  // allow is refused, as nothing of the guest's listens there), and the
  // relay's its own.
  assert.deepEqual((await run(runtime, tcpGuest(other), { allow: [`127.0.0.1:${port}`], relay: { url } })).status, { kind: "exited", code: 111 });
  assert.deepEqual((await run(runtime, tcpGuest(other), { allow: [`127.0.0.1:${other}`], relay: { url } })).status, { kind: "exited", code: 101 });
  // A relay that is not there is ENETUNREACH too.
  assert.deepEqual((await run(runtime, tcpGuest(port), { allow: [`127.0.0.1:${port}`], relay: { url: "ws://127.0.0.1:1/" } })).status, { kind: "exited", code: 101 });
  for (const bad of [{ url: "http://127.0.0.1/" }, { url: "not a url" }, { url, protocols: ["a b"] }, { url, protocols: ["a", "a"] }, null]) {
    assert.throws(() => runtime.run({ program: "/guest", files: { "/guest": tcpGuest(port) }, network: { allow: [], relay: bad } }), { kind: "invalid-program" }, JSON.stringify(bad));
  }
});

test("a reply longer than the relay's window comes through whole", async (t) => {
  const reply = Uint8Array.from({ length: 4 * WINDOW + 12345 }, (_, index) => (index * 7) & 255);
  const port = await server(t, socket => { socket.resume(); socket.end(reply); });
  const { url } = await relay(t, { allow: [`127.0.0.1:${port}`] });
  const reached = await run(await launcher(t), tcpGuest(port), { allow: [`127.0.0.1:${port}`], relay: { url } });
  assert.deepEqual(reached.status, { kind: "exited", code: 0 });
  assert.equal(reached.stdout.length, reply.length);
  assert.ok(reached.stdout.every((byte, index) => byte === reply[index]));
});

test("the relay resolves names for the DNS stub, within both allow lists", async (t) => {
  const runtime = await launcher(t);
  const ask = async (name, url) => {
    const bytes = data(53), question = query(name);
    new DataView(bytes.buffer).setUint32(0x38, question.length, true);
    bytes.set(question, 0x40);
    const { status, stdout } = await run(runtime, elf(hex(DNS), bytes), { allow: ["localhost:80", "*.localhost"], relay: { url } });
    assert.deepEqual(status, { kind: "exited", code: 0 });
    return stdout;
  };
  const { url } = await relay(t, { allow: ["localhost"] });
  const answer = await ask("localhost", url);
  assert.deepEqual([...answer.subarray(0, 4)], [0x12, 0x34, 0x81, 0x80]);
  assert.ok(answer[7] >= 1, "at least one A record");
  assert.deepEqual([...answer.subarray(answer.length - 4)], [127, 0, 0, 1]);
  assert.equal((await ask("blocked.example", url))[3] & 15, 3, "NXDOMAIN: the kernel's list");
  assert.equal((await ask("app.localhost", url))[3] & 15, 3, "NXDOMAIN: the relay's list");
});

test("a ticket lets a client connect to what an allowed name resolved to", async (t) => {
  const port = await server(t, echo);
  const { url } = await relay(t, { allow: [`localhost:${port}`], resolve: async () => [{ address: "127.0.0.1" }, { address: "10.0.0.1" }] });
  const resolver = await client(url);
  resolver.send({ v: 1, op: "resolve", name: "LocalHost." });
  const resolved = await resolver.next();
  // The private address is left out: only the loopback, for localhost.
  assert.deepEqual(resolved.addresses.map(item => item.address), ["127.0.0.1"]);
  // The relay leaves the closing to the client.
  assert.equal(await resolver.next(100), undefined);
  resolver.ws.close();
  const open = async tickets => {
    const connection = await client(url);
    connection.send({ v: 1, op: "open", address: `127.0.0.1:${port}`, tickets });
    return { connection, reply: await connection.next() };
  };
  const { connection, reply } = await open([{ name: "localhost", ticket: resolved.addresses[0].ticket }]);
  assert.equal(reply.op, "connected");
  connection.send(new TextEncoder().encode("xping"));
  connection.send({ op: "end" });
  // The relay credits the bytes it wrote to the peer.
  const skip = async () => { let item; do item = await connection.next(); while (item?.op === "credit"); return item; };
  assert.equal(new TextDecoder().decode(await skip()), "ping");
  assert.deepEqual(await skip(), { op: "end" });
  connection.ws.close();
  assert.deepEqual(await skip(), { closed: 1000 });
  const forged = resolved.addresses[0].ticket.replace(/.$/, last => last === "A" ? "B" : "A");
  for (const tickets of [undefined, [], [{ name: "localhost", ticket: forged }], [{ name: "other.localhost", ticket: resolved.addresses[0].ticket }], [{ name: "localhost", ticket: "1.x" }]]) {
    const refused = await open(tickets);
    assert.deepEqual(refused.reply, { op: "failed", errno: 101 }, JSON.stringify(tickets));
    refused.connection.ws.close();
  }
  // A request of another version is refused.
  const old = await client(url);
  old.send({ v: 2, op: "resolve", name: "localhost" });
  assert.deepEqual(await old.next(), { closed: 1008 });
});

test("the relay tells every ending behind all that came, and waits for no credit to find it", async (t) => {
  const sizes = window => [0, 1, window - 1, window, window + 1, 2 * window, 5 * window + 1];
  await Promise.all([undefined, LIMITED_WINDOW].flatMap(asked => ["half", "close", "reset"].flatMap(ending => sizes(asked ?? WINDOW).map(async size => {
    const window = asked ?? WINDOW, name = `${asked} ${ending} ${size}`, bytes = Uint8Array.from({ length: size }, (_, i) => i % 251);
    let peer;
    const port = await server(t, socket => {
      peer = socket; socket.on("error", () => {}); socket.resume();
      const end = () => { if (ending === "half") socket.end(); else if (ending === "close") { socket.end(); socket.destroySoon(); } else setTimeout(() => socket.resetAndDestroy(), 200); };
      if (size) socket.write(bytes, end); else end();
    });
    t.after(() => peer?.destroy());
    const { url } = await relay(t, { allow: [`127.0.0.1:${port}`] }), connection = await client(url);
    connection.send({ v: 1, op: "open", address: `127.0.0.1:${port}`, ...(asked && { window: asked }) });
    const connected = await connection.next(5000);
    assert.equal(connected?.op, "connected", name); assert.equal(connected.window, window, name);
    // Nothing is credited until all that may come ahead has.
    let got = Buffer.alloc(0), last;
    const take = async timeout => { while ((last = await connection.next(timeout)) instanceof Uint8Array) got = Buffer.concat([got, last]); };
    await take(size <= window ? 5000 : 700);
    assert.equal(got.length, Math.min(size, window), name);
    if (size > window) assert.equal(last, undefined, name);
    let credited = 0;
    while (last === undefined && credited < got.length) {
      connection.send({ op: "credit", bytes: got.length - credited }); credited = got.length;
      while (last === undefined && got.length === credited) { last = await connection.next(5000); assert.notEqual(last, undefined, name); if (last instanceof Uint8Array) { got = Buffer.concat([got, last]); last = undefined; } }
    }
    assert.deepEqual(last, ending === "reset" ? { op: "failed", errno: 104 } : { op: "end" }, name);
    // A host may drop with a reset what the relay had not read.
    assert.ok(got.equals(Buffer.from(bytes.subarray(0, got.length))), name);
    if (ending !== "reset") assert.equal(got.length, size, name);
    connection.ws.close();
  }))));
});

test("a client whose send failed hears of it behind what it reads soon, and at once else", async (t) => {
  const size = 2 * LIMITED_WINDOW;
  await Promise.all([0, 1].map(async reads => {
    // More than the window, and a reset once the client sent something: the relay holds the rest.
    const port = await server(t, socket => { socket.on("error", () => {}); socket.write(new Uint8Array(size)); socket.once("data", () => socket.resetAndDestroy()); });
    const { url } = await relay(t, { allow: [`127.0.0.1:${port}`] }), connection = await client(url);
    connection.send({ v: 1, op: "open", address: `127.0.0.1:${port}`, window: LIMITED_WINDOW });
    assert.equal((await connection.next(5000)).op, "connected");
    let got = 0, item;
    while (got < LIMITED_WINDOW) got += (await connection.next(5000)).length;
    connection.send(new Uint8Array(1));
    assert.equal((await connection.next(5000)).op, "credit");
    // Until something sent fails nothing tells of the reset.
    assert.equal(await connection.next(300), undefined);
    connection.send(new Uint8Array(1));
    if (reads) connection.send({ op: "credit", bytes: LIMITED_WINDOW });
    while ((item = await connection.next(5000)) instanceof Uint8Array || item.op === "credit") got += item.length ?? 0;
    assert.equal(item.op, "failed");
    assert.equal(got, reads ? size : LIMITED_WINDOW);
    connection.ws.close();
  }));
});

test("the relay credits what comes for a peer that is gone", async (t) => {
  const port = await server(t, socket => { socket.on("error", () => {}); socket.once("data", () => socket.resetAndDestroy()); });
  const { url } = await relay(t, { allow: [`127.0.0.1:${port}`] }), connection = await client(url);
  connection.send({ v: 1, op: "open", address: `127.0.0.1:${port}` });
  assert.equal((await connection.next()).op, "connected");
  let credited = 0, item;
  connection.send(new Uint8Array(100));
  while ((item = await connection.next(5000))?.op !== "failed") credited += item.bytes;
  connection.send(new Uint8Array(1000));
  while (credited < 1100) credited += (await connection.next(5000)).bytes;
  assert.equal(credited, 1100);
  connection.ws.close();
});

test("the relay sends no more than its window ahead of the credit", async (t) => {
  const size = 4 * WINDOW;
  const port = await server(t, socket => { socket.resume(); socket.end(new Uint8Array(size)); });
  const { url } = await relay(t, { allow: [`127.0.0.1:${port}`] });
  const connection = await client(url);
  connection.send({ v: 1, op: "open", address: `127.0.0.1:${port}` });
  assert.equal((await connection.next()).op, "connected");
  let received = 0, item;
  const take = async until => { while (received < until && (item = await connection.next()) instanceof Uint8Array) received += item.length; };
  await take(WINDOW);
  await new Promise(resolve => setTimeout(resolve, 300));
  // What the relay had already read when it paused may follow, but nothing more.
  while ((item = await connection.next(100)) instanceof Uint8Array) received += item.length;
  assert.equal(item, undefined);
  assert.ok(received >= WINDOW && received < WINDOW + 128 * 1024, `received ${received}`);
  while (received < size) {
    connection.send({ op: "credit", bytes: received });
    const before = received;
    await take(before + 1);
  }
  assert.equal(received, size);
});

test("the relay gives back what credit it has not used", async (t) => {
  const port = await server(t, socket => { socket.on("error", () => {}); socket.on("data", chunk => socket.write(new Uint8Array(Number(chunk.toString())))); });
  const { url } = await relay(t, { allow: [`127.0.0.1:${port}`] }), connection = await client(url);
  const take = async bytes => { let got = 0, item; while (got < bytes) { item = await connection.next(5000); got += item instanceof Uint8Array ? item.length : 0; } assert.equal(got, bytes); };
  const withdraw = async bytes => { connection.send({ op: "withdraw", bytes }); let item; while ((item = await connection.next(5000)).op === "credit"); return item; };
  connection.send({ v: 1, op: "open", address: `127.0.0.1:${port}`, window: LIMITED_WINDOW });
  assert.equal((await connection.next(5000)).window, LIMITED_WINDOW);
  // Credit goes beyond the window that was asked for, up to WINDOW in all.
  connection.send({ op: "credit", bytes: LIMITED_WINDOW });
  connection.send(Buffer.from("20000"));
  await take(20_000);
  assert.deepEqual(await withdraw(10_000), { op: "withdrawn", bytes: 10_000 });
  // What is left goes, and nothing after it; no more than that is given back.
  connection.send(Buffer.from("5000"));
  await take(2 * LIMITED_WINDOW - 30_000);
  assert.deepEqual(await withdraw(1), { op: "withdrawn", bytes: 0 });
  connection.send({ op: "credit", bytes: 2 * WINDOW });
  await take(5000 - (2 * LIMITED_WINDOW - 30_000));
  assert.deepEqual(await withdraw(2 * WINDOW), { op: "withdrawn", bytes: WINDOW - (5000 - (2 * LIMITED_WINDOW - 30_000)) });
  connection.ws.close();
});

test("a peer that writes before it reads does not stall a long upload", async (t) => {
  // The peer reads nothing until its whole reply is written, so the upload
  // waits on the reply's credit and the reply on the upload's; each is more
  // than the loopback's socket buffers hold.
  const size = 64 * WINDOW, reply = new Uint8Array(size), chunk = new Uint8Array(65536);
  const port = await server(t, socket => {
    socket.pause();
    let uploaded = 0;
    socket.write(reply, () => socket.resume());
    socket.on("data", bytes => { uploaded += bytes.length; if (uploaded === size) socket.end(); });
  });
  const { url } = await relay(t, { allow: [`127.0.0.1:${port}`] });
  const ws = new WebSocket(url);
  ws.binaryType = "arraybuffer";
  const done = await new Promise((resolve, reject) => {
    let sent = 0, unacked = 0, received = 0;
    const upload = () => { while (sent < size && unacked < WINDOW) { ws.send(chunk); sent += chunk.length; unacked += chunk.length; } };
    ws.addEventListener("open", () => ws.send(JSON.stringify({ v: 1, op: "open", address: `127.0.0.1:${port}` })));
    ws.addEventListener("message", event => {
      if (typeof event.data !== "string") { received += event.data.byteLength; ws.send(JSON.stringify({ op: "credit", bytes: event.data.byteLength })); return; }
      const message = JSON.parse(event.data);
      if (message.op === "connected") upload();
      else if (message.op === "credit") { unacked -= message.bytes; upload(); }
      else if (message.op === "end") resolve({ sent, received });
      else reject(new Error(event.data));
    });
    ws.addEventListener("close", () => reject(new Error("closed")));
  });
  ws.close();
  assert.deepEqual(done, { sent: size, received: size });
});

test("the relay refuses connections beyond its cap", async (t) => {
  const { url } = await relay(t, { allow: ["localhost"], maxConnections: 1 });
  const first = await client(url);
  await assert.rejects(client(url));
  first.ws.close();
  assert.deepEqual(await first.next(), { closed: 1000 });
  await new Promise(resolve => setTimeout(resolve, 50));
  // One that the relay closed still counts while its client has not answered the close frame.
  const { port } = new URL(url), raw = connect(Number(port), "127.0.0.1");
  t.after(() => raw.destroy());
  const switched = new Promise(resolve => raw.once("data", resolve));
  raw.write("GET / HTTP/1.1\r\nHost: relay\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n");
  assert.match(String(await switched), /^HTTP\/1.1 101/);
  const closed = new Promise(resolve => raw.once("data", resolve));
  raw.write(Uint8Array.of(0x81, 0x00)); // unmasked: a protocol error
  assert.deepEqual([...(await closed).subarray(0, 4)], [0x88, 2, 0x03, 0xea]);
  await assert.rejects(client(url));
  raw.destroy();
  await new Promise(resolve => setTimeout(resolve, 50));
  (await client(url)).ws.close();
});

test("the relay picks a subprotocol the client offered, and checks the origin", async (t) => {
  const { url } = await relay(t, { allow: ["localhost"], origins: ["https://app.example"] });
  const handshake = (headers) => new Promise((resolve, reject) => {
    const call = request(url.replace("ws:", "http:"), { headers: { Connection: "Upgrade", Upgrade: "websocket", "Sec-WebSocket-Version": "13", "Sec-WebSocket-Key": "dGhlIHNhbXBsZSBub25jZQ==", ...headers } });
    call.on("upgrade", (response, socket) => { socket.destroy(); resolve(response); });
    call.on("response", response => { response.resume(); resolve(response); });
    call.on("error", reject);
    call.end();
  });
  const origin = { Origin: "https://app.example" };
  assert.equal((await handshake({ Origin: "https://evil.example" })).statusCode, 403);
  assert.equal((await handshake({})).statusCode, 403);
  const plain = await handshake(origin);
  assert.equal(plain.statusCode, 101);
  assert.equal(plain.headers["sec-websocket-accept"], "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
  assert.equal(plain.headers["sec-websocket-protocol"], undefined);
  const lambda = await handshake({ ...origin, "Sec-WebSocket-Protocol": "lambda-microvms, lambda-microvms.authentication.abc, lambda-microvms.port.8080" });
  assert.equal(lambda.headers["sec-websocket-protocol"], "lambda-microvms");
  const own = await handshake({ ...origin, "Sec-WebSocket-Protocol": `lambda-microvms, ${PROTOCOL}` });
  assert.equal(own.headers["sec-websocket-protocol"], PROTOCOL);
});

test("the relay reads its allow list as the kernel does", () => {
  assert.deepEqual(parseRule("GitHub.com:443"), { name: "github.com", subdomains: false, port: 443 });
  assert.deepEqual(parseRule("*.example.org"), { name: "example.org", subdomains: true, port: undefined });
  assert.deepEqual(parseRule("127.0.0.1:8080"), { ip: "127.0.0.1", port: 8080 });
  assert.deepEqual(parseRule("[::1]:9000"), { ip: "::1", port: 9000 });
  assert.deepEqual(parseRule("2001:db8::1"), { ip: "2001:db8::1", port: undefined });
  assert.deepEqual(parseRule("999.1.1.1"), { name: "999.1.1.1", subdomains: false, port: undefined });
  for (const bad of ["", "a:b", "a:0", "[::1", "[::1]x", "bad name", "a..b", "a:70000", "[1.2.3.4]"]) assert.throws(() => parseRule(bad), TypeError, bad);
  for (const [name, ip, ok] of [
    ["github.com", "140.82.112.3", true], ["github.com", "2606:50c0:8000::153", true],
    ["evil.example.org", "127.0.0.1", false], ["evil.example.org", "10.1.2.3", false], ["evil.example.org", "172.16.0.1", false],
    ["evil.example.org", "192.168.1.1", false], ["evil.example.org", "169.254.169.254", false], ["evil.example.org", "100.64.0.1", false],
    ["evil.example.org", "0.0.0.0", false], ["evil.example.org", "::1", false], ["evil.example.org", "fd00::1", false],
    ["evil.example.org", "fe80::1", false], ["evil.example.org", "::ffff:10.0.0.1", false], ["evil.example.org", "64:ff9b::7f00:1", false],
    ["evil.example.org", "64:ff9b::c0a8:101", false], ["github.com", "64:ff9b::8c52:7003", true], ["evil.example.org", "2002:a00:1::1", false],
    ["github.com", "2002:8c52:7003::1", true], ["localhost", "127.0.0.1", true], ["localhost", "::1", true],
    ["app.localhost", "127.0.0.2", true], ["localhost", "10.0.0.1", false],
  ]) assert.equal(reachable(name, canonicalIp(ip)), ok, `${name} ${ip}`);
});
