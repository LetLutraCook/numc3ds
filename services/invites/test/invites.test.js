import assert from "node:assert/strict";
import { createServer } from "node:http";
import { registerHooks } from "node:module";
import { after, before, beforeEach, test } from "node:test";
import { requestTurn } from "../src/turn.js";

registerHooks({
  resolve: (name, context, next) => name === "cloudflare:workers"
    ? { url: "data:text/javascript,export class DurableObject { constructor(ctx, env) { this.ctx = ctx; this.env = env; } }", shortCircuit: true }
    : next(name, context),
});
const { default: worker, InviteRooms } = await import("../src/index.js");

const realNow = Date.now;
const realFetch = globalThis.fetch;
let offset = 0;
let storage;
let rooms;
let env;
let server;
let base;
let address = 0;

// a Durable Object that was put to sleep starts again from its storage
async function restart() {
  let ready;
  const ctx = {
    blockConcurrencyWhile: (load) => { ready = load(); },
    storage: {
      list: async () => new Map([...storage].map(([key, value]) => [key, structuredClone(value)])),
      put: async (key, value) => { storage.set(key, structuredClone(value)); },
      delete: async (key) => storage.delete(key),
    },
  };
  rooms = new InviteRooms(ctx, env);
  await ready;
}

before(async () => {
  Date.now = () => realNow() + offset;
  globalThis.fetch = async (url, options) => {
    if (!String(url).startsWith("https://rtc.live.cloudflare.com/")) {
      return realFetch(url, options);
    }
    return Response.json({ iceServers: [
      { urls: ["stun:stun.cloudflare.com:3478"] },
      { urls: ["turn:turn.cloudflare.com:3478?transport=tcp", "turn:turn.cloudflare.com:3478?transport=udp"], username: "u", credential: "c" },
    ] }, { status: 201 });
  };
  server = createServer(async (request, response) => {
    const chunks = [];
    for await (const chunk of request) chunks.push(chunk);
    const answer = await worker.fetch(new Request(base + request.url, {
      method: request.method, headers: request.headers, body: chunks.length ? Buffer.concat(chunks) : undefined,
    }), env);
    response.writeHead(answer.status, Object.fromEntries(answer.headers));
    response.end(Buffer.from(await answer.arrayBuffer()));
  });
  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  base = "http://127.0.0.1:" + server.address().port;
});

after(() => {
  server.closeAllConnections();
  server.close();
  globalThis.fetch = realFetch;
  Date.now = realNow;
});

beforeEach(async () => {
  storage = new Map();
  address++;
  env = { TURN_KEY_ID: "key", TURN_KEY_SECRET: "secret", ROOMS: { idFromName: (name) => name, get: () => rooms } };
  await restart();
});

async function send(method, path, { token, body = {}, ip = "198.51.100." + address } = {}) {
  const response = await fetch(base + path, {
    method,
    headers: { "Content-Type": "application/json", "CF-Connecting-IP": ip, ...token && { Authorization: "Bearer " + token } },
    body: method === "POST" ? (typeof body === "string" ? body : JSON.stringify(body)) : undefined,
  });
  return { status: response.status, body: await response.json() };
}

// the checks of read_reply() in invite_coordinator.cpp
const hex = (value, length) => assert.match(value, new RegExp("^[0-9a-f]{" + length + "}$"));
const time = (value) => assert.ok(Number.isInteger(value) && value > 0);
function peer(value) {
  hex(value.id, 32);
  hex(value.packetKey, 64);
  assert.ok(Number.isInteger(value.slot) && value.slot >= 1 && value.slot <= 29);
  assert.ok(Array.isArray(value.candidates) && value.candidates.length <= 4);
}
const checks = {
  invite: (body) => { assert.match(body.code, /^\d{4}-\d{4}$/); time(body.expiresAt); },
  create: (body) => { checks.invite(body); hex(body.room, 32); hex(body.token, 64); },
  guest: (body) => { hex(body.room, 32); time(body.expiresAt); hex(body.token, 64); peer(body); },
  host: (body) => {
    hex(body.room, 32);
    time(body.expiresAt);
    assert.ok(body.peers.length <= 29);
    body.peers.forEach(peer);
    assert.equal(new Set(body.peers.map((entry) => entry.slot)).size, body.peers.length);
  },
  turn: (body) => {
    assert.deepEqual([body.host, body.port, body.username, body.credential], ["turn.cloudflare.com", 3478, "u", "c"]);
    time(body.expiresAt);
  },
  closed: () => {},
};
async function ok(kind, ...request) {
  const answer = await send(...request);
  assert.equal(answer.status, 200, JSON.stringify(answer.body));
  time(answer.body.serverTime);
  checks[kind](answer.body);
  return answer.body;
}
async function refused(status, ...request) {
  assert.equal((await send(...request)).status, status);
}

const nonce = (index) => String(index).padStart(32, "0");
const open = (capacity = 3) => ok("create", "POST", "/v1/rooms", { body: { capacity } });
const join = (code, index = 1) => ok("guest", "POST", "/v1/invites/" + code + "/join", { body: { nonce: nonce(index) } });
const hostPath = (room) => "/v1/rooms/" + room.room;
const guestPath = (guest) => "/v1/rooms/" + guest.room + "/peers/" + guest.id;
const candidate = (kind, value, port = 5000) => ({ kind, address: value, port });

test("a host and a guest find each other", async () => {
  const host = await open();
  await ok("turn", "POST", hostPath(host) + "/turn", { token: host.token });
  const hostCandidates = [candidate("relay", "141.101.90.1"), candidate("srflx", "203.0.113.5"), candidate("host", "192.168.1.20")];
  await ok("host", "POST", hostPath(host) + "/host", { token: host.token, body: { candidates: hostCandidates } });

  const guest = await join(host.code);
  assert.deepEqual(guest.candidates, hostCandidates);
  await ok("turn", "POST", guestPath(guest) + "/turn", { token: guest.token });
  const guestCandidates = [candidate("srflx", "203.0.113.9", 65535)];
  await ok("guest", "POST", guestPath(guest), { token: guest.token, body: { candidates: guestCandidates } });

  const seen = await ok("host", "GET", hostPath(host) + "/host", { token: host.token });
  assert.deepEqual(seen.peers, [{ id: guest.id, slot: guest.slot, packetKey: guest.packetKey, candidates: guestCandidates }]);
  assert.equal((await ok("guest", "GET", guestPath(guest), { token: guest.token })).packetKey, guest.packetKey);

  await ok("closed", "DELETE", guestPath(guest), { token: guest.token });
  assert.equal((await ok("host", "GET", hostPath(host) + "/host", { token: host.token })).peers.length, 0);
  await ok("closed", "DELETE", hostPath(host) + "/host", { token: host.token });
  await refused(410, "GET", hostPath(host) + "/host", { token: host.token });
  assert.equal(storage.size, 0);
});

test("asking again with the same nonce returns the same guest", async () => {
  const host = await open(1);
  assert.equal((await join(host.code)).id, (await join(host.code)).id);
});

test("a full world refuses guests until it grows or someone leaves", async () => {
  const host = await open(1);
  const first = await join(host.code, 1);
  const second = ["POST", "/v1/invites/" + host.code + "/join", { body: { nonce: nonce(2) } }];
  await refused(409, ...second);
  await ok("host", "POST", hostPath(host) + "/capacity", { token: host.token, body: { capacity: 2 } });
  assert.equal((await ok("guest", ...second)).slot, 2);
  await ok("closed", "DELETE", guestPath(first), { token: first.token });
  assert.equal((await join(host.code, 3)).slot, 1);
});

test("a new code replaces the old one and keeps the guests", async () => {
  const host = await open();
  await join(host.code);
  const next = await ok("invite", "POST", hostPath(host) + "/invite", { token: host.token });
  await refused(410, "POST", "/v1/invites/" + host.code + "/join", { body: { nonce: nonce(2) } });
  await join(next.code, 2);
  assert.equal((await ok("host", "GET", hostPath(host) + "/host", { token: host.token })).peers.length, 2);
});

test("rooms survive a restart and end when the host is gone", async () => {
  const host = await open();
  const guest = await join(host.code);
  await restart();
  await ok("host", "GET", hostPath(host) + "/host", { token: host.token });
  await ok("guest", "GET", guestPath(guest), { token: guest.token });
  offset += 110000;
  await ok("host", "GET", hostPath(host) + "/host", { token: host.token });
  offset += 20000;
  assert.equal((await ok("host", "GET", hostPath(host) + "/host", { token: host.token })).peers.length, 0);
  offset += 130000;
  await refused(410, "POST", "/v1/invites/" + host.code + "/join", { body: { nonce: nonce(2) } });
  assert.equal(storage.size, 0);
});

test("strangers and broken requests are refused", async () => {
  const host = await open();
  const guest = await join(host.code);
  await refused(401, "GET", hostPath(host) + "/host", { token: guest.token });
  await refused(401, "GET", hostPath(host) + "/host");
  await refused(401, "GET", guestPath(guest), { token: host.token });
  await refused(401, "POST", hostPath(host) + "/turn", { token: guest.token });
  await refused(401, "POST", guestPath(guest) + "/turn");
  await refused(400, "POST", "/v1/rooms", { body: { capacity: 30 } });
  await refused(400, "POST", "/v1/rooms", { body: { capacity: 0 } });
  await refused(400, "POST", "/v1/rooms", { body: "{" });
  await refused(400, "POST", "/v1/rooms", { body: "null" });
  await refused(400, "POST", "/v1/rooms", { body: JSON.stringify({ capacity: 1, fill: "x".repeat(5000) }) });
  await refused(400, "POST", "/v1/invites/" + host.code + "/join", { body: { nonce: "x" } });
  await refused(404, "GET", "/v1/other");
  await refused(404, "GET", "/other");
});

test("candidates that would end the other console's session are left out", async () => {
  const host = await open();
  const guest = await join(host.code);
  const good = candidate("host", "10.0.0.2");
  const bad = [candidate("host", "127.0.0.1"), candidate("host", "224.0.0.1"), candidate("other", "1.1.1.1")];
  await ok("guest", "POST", guestPath(guest), { token: guest.token, body: { candidates: [good, ...bad] } });
  await ok("host", "POST", hostPath(host) + "/host", { token: host.token, body: { candidates: [
    candidate("host", "0.0.0.0"), candidate("host", "1.2.3.04"), candidate("host", "1.2.3.4", 0), null] } });
  assert.deepEqual((await ok("host", "GET", hostPath(host) + "/host", { token: host.token })).peers[0].candidates, [good]);
  assert.deepEqual((await ok("guest", "GET", guestPath(guest), { token: guest.token })).candidates, []);
  await refused(400, "POST", guestPath(guest), { token: guest.token, body: { candidates: Array(5).fill(good) } });
});

test("guessing codes is slowed down for each address", async () => {
  const guess = (ip) => send("POST", "/v1/invites/0000-0000/join", { ip, body: { nonce: nonce(1) } });
  for (let index = 0; index < 20; index++) {
    assert.equal((await guess("2001:db8:1:2::" + index)).status, 410);
  }
  assert.equal((await guess("2001:db8:1:2:ffff::1")).status, 429);
  assert.equal((await guess("2001:db8:1:3::1")).status, 410);
  offset += 60000;
  assert.equal((await guess("2001:db8:1:2::1")).status, 410);
});

test("29 guests fit in the answer buffer of the game", async () => {
  const host = await open(29);
  for (let index = 1; index <= 29; index++) {
    offset += 5000;
    const guest = await join(host.code, index);
    await ok("guest", "POST", guestPath(guest), { token: guest.token, body: { candidates: Array(4).fill(candidate("srflx", "203.100.113.255", 65535)) } });
    await ok("host", "GET", hostPath(host) + "/host", { token: host.token });
  }
  const seen = await ok("host", "GET", hostPath(host) + "/host", { token: host.token });
  assert.ok(seen.peers.length >= 20);
  assert.ok(JSON.stringify(seen.peers[0]).length * 29 + 200 < 1024 + 29 * 1024);
});

test("without a working relay the host gets an error it retries", async () => {
  const host = await open();
  delete env.TURN_KEY_ID;
  await restart();
  await refused(503, "POST", hostPath(host) + "/turn", { token: host.token });
  assert.equal((await send("GET", "/")).body.relay, false);
  const keys = { TURN_KEY_ID: "a", TURN_KEY_SECRET: "b" };
  assert.equal(await requestTurn(keys, async () => new Response("", { status: 403 })), null);
  assert.equal(await requestTurn(keys, async () => { throw new Error("offline"); }), null);
  assert.equal(await requestTurn(keys, async () => Response.json({ iceServers: [] })), null);
});
