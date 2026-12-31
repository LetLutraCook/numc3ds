// Invite rooms: a host opens a room and gets a code, guests join with it, both sides exchange network candidates here.
// The game talks to this from core/network/invites/invite_coordinator.cpp.

const MAX_PEERS = 29;
const MAX_CANDIDATES = 4;
const MAX_ROOMS = 5000;
const CODE_LIFETIME = 24 * 60 * 60 * 1000;
// hosts ask every 2 seconds, connected guests every 15
const HOST_TIMEOUT = 2 * 60 * 1000;
const GUEST_TIMEOUT = 2 * 60 * 1000;
const SWEEP_INTERVAL = 10 * 1000;
const RATE_WINDOW = 60 * 1000;
const RATE_LIMITS = { create: 10, join: 20, turn: 30 };

class HttpError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

function randomHex(bytes) {
  return Array.from(crypto.getRandomValues(new Uint8Array(bytes)), (value) => value.toString(16).padStart(2, "0")).join("");
}

function randomCode() {
  const limit = 4200000000; // the largest multiple of 10^8 below 2^32, so every code is equally likely
  let value;
  do {
    value = crypto.getRandomValues(new Uint32Array(1))[0];
  } while (value >= limit);
  const digits = String(value % 100000000).padStart(8, "0");
  return digits.slice(0, 4) + "-" + digits.slice(4);
}

function isHex(value, length) {
  return typeof value === "string" && value.length === length && /^[0-9a-f]+$/.test(value);
}

function readCapacity(body, minimum) {
  if (!Number.isInteger(body.capacity) || body.capacity < minimum || body.capacity > MAX_PEERS) {
    throw new HttpError(400, "invalid capacity");
  }
  return body.capacity;
}

function usableAddress(address) {
  const parts = typeof address === "string" ? address.split(".") : [];
  if (parts.length !== 4 || !parts.every((part) => /^(0|[1-9]\d{0,2})$/.test(part) && Number(part) <= 255)) {
    return false;
  }
  const first = Number(parts[0]);
  return first !== 0 && first !== 127 && first < 224;
}

// One unusable candidate would end the session of the console that receives it, so those are left out.
function readCandidates(body) {
  if (!Array.isArray(body.candidates) || body.candidates.length > MAX_CANDIDATES) {
    throw new HttpError(400, "invalid candidates");
  }
  return body.candidates
    .filter((entry) => entry && ["host", "srflx", "relay"].includes(entry.kind) && usableAddress(entry.address) &&
                       Number.isInteger(entry.port) && entry.port > 0 && entry.port <= 65535)
    .map(({ kind, address, port }) => ({ kind, address, port }));
}

// store: put(room) and remove(id); turn: async () => { host, port, username, credential, expiresAt }
export class InviteService {
  constructor({ store, turn, rooms = [], now = Date.now }) {
    this.store = store;
    this.turn = turn;
    this.now = now;
    this.rooms = new Map();
    this.codes = new Map();
    this.rates = new Map();
    this.sweptAt = now();
    for (const room of rooms) {
      room.seenAt = now();
      room.peers.forEach((peer) => { peer.seenAt = now(); });
      this.rooms.set(room.id, room);
      this.codes.set(room.code, room);
    }
  }

  async handle({ method, path, token, client, body }) {
    try {
      this.sweep();
      return { status: 200, body: { ...await this.route(method, path, token, client, body), serverTime: this.now() } };
    } catch (error) {
      if (!(error instanceof HttpError)) {
        throw error;
      }
      return { status: error.status, body: { error: error.message, serverTime: this.now() } };
    }
  }

  route(method, path, token, client, body) {
    const parts = path.split("/").slice(1);
    const route = method + " " + parts.map((part, index) => (index === 2 || index === 4 ? "*" : part)).join("/");
    switch (route) {
      case "POST v1/rooms":
        return this.create(client, body);
      case "POST v1/invites/*/join":
        return this.join(parts[2], client, body);
      case "POST v1/rooms/*/invite":
        return this.rotate(this.hostRoom(parts[2], token));
      case "POST v1/rooms/*/turn":
        this.hostRoom(parts[2], token);
        return this.credentials(client);
      case "POST v1/rooms/*/capacity":
        return this.setCapacity(this.hostRoom(parts[2], token), body);
      case "GET v1/rooms/*/host":
        return this.hostView(this.hostRoom(parts[2], token));
      case "POST v1/rooms/*/host":
        return this.publishHost(this.hostRoom(parts[2], token), body);
      case "DELETE v1/rooms/*/host":
        return this.close(this.hostRoom(parts[2], token));
      case "GET v1/rooms/*/peers/*":
        return this.guestView(...this.guest(parts[2], parts[4], token));
      case "POST v1/rooms/*/peers/*":
        return this.publishGuest(...this.guest(parts[2], parts[4], token), body);
      case "DELETE v1/rooms/*/peers/*":
        return this.leave(...this.guest(parts[2], parts[4], token));
      case "POST v1/rooms/*/peers/*/turn":
        this.guest(parts[2], parts[4], token);
        return this.credentials(client);
      default:
        throw new HttpError(404, "no such address");
    }
  }

  create(client, body) {
    const capacity = readCapacity(body, 1);
    this.limit("create", client);
    if (this.rooms.size >= MAX_ROOMS) {
      throw new HttpError(503, "too many rooms");
    }
    const room = { id: randomHex(16), token: randomHex(32), capacity, candidates: [], peers: [], seenAt: this.now() };
    this.assignCode(room);
    this.rooms.set(room.id, room);
    this.store.put(room);
    return { room: room.id, token: room.token, code: room.code, expiresAt: room.codeExpiresAt };
  }

  rotate(room) {
    this.assignCode(room);
    this.store.put(room);
    return { code: room.code, expiresAt: room.codeExpiresAt };
  }

  join(code, client, body) {
    if (!isHex(body.nonce, 32)) {
      throw new HttpError(400, "invalid nonce");
    }
    this.limit("join", client);
    const room = this.codes.get(code);
    if (!room || room.codeExpiresAt <= this.now()) {
      throw new HttpError(410, "invite expired");
    }
    // a console that missed the answer asks again with the same nonce
    let peer = room.peers.find((entry) => entry.nonce === body.nonce);
    if (!peer) {
      if (room.peers.length >= room.capacity) {
        throw new HttpError(409, "world is full");
      }
      let slot = 1;
      while (room.peers.some((entry) => entry.slot === slot)) {
        slot++;
      }
      peer = { id: randomHex(16), token: randomHex(32), nonce: body.nonce, slot, packetKey: randomHex(32), candidates: [] };
      room.peers.push(peer);
      this.store.put(room);
    }
    peer.seenAt = this.now();
    return this.guestView(room, peer);
  }

  setCapacity(room, body) {
    room.capacity = readCapacity(body, 0);
    this.store.put(room);
    return this.hostView(room);
  }

  publishHost(room, body) {
    room.candidates = readCandidates(body);
    this.store.put(room);
    return this.hostView(room);
  }

  publishGuest(room, peer, body) {
    peer.candidates = readCandidates(body);
    this.store.put(room);
    return this.guestView(room, peer);
  }

  close(room) {
    this.rooms.delete(room.id);
    this.codes.delete(room.code);
    this.store.remove(room.id);
    return {};
  }

  leave(room, peer) {
    room.peers.splice(room.peers.indexOf(peer), 1);
    this.store.put(room);
    return {};
  }

  async credentials(client) {
    this.limit("turn", client);
    const turn = await this.turn();
    if (!turn) {
      throw new HttpError(503, "relay unavailable");
    }
    return turn;
  }

  hostView(room) {
    return {
      room: room.id,
      expiresAt: room.codeExpiresAt,
      peers: room.peers.map(({ id, slot, packetKey, candidates }) => ({ id, slot, packetKey, candidates })),
    };
  }

  // the candidates are the host's
  guestView(room, peer) {
    return {
      room: room.id,
      expiresAt: room.codeExpiresAt,
      token: peer.token,
      id: peer.id,
      slot: peer.slot,
      packetKey: peer.packetKey,
      candidates: room.candidates,
    };
  }

  hostRoom(id, token) {
    const room = this.rooms.get(id);
    if (!room) {
      throw new HttpError(410, "room closed");
    }
    if (token !== room.token) {
      throw new HttpError(401, "wrong token");
    }
    room.seenAt = this.now();
    return room;
  }

  guest(roomId, id, token) {
    const room = this.rooms.get(roomId);
    const peer = room && room.peers.find((entry) => entry.id === id);
    if (!peer) {
      throw new HttpError(410, "room closed");
    }
    if (token !== peer.token) {
      throw new HttpError(401, "wrong token");
    }
    peer.seenAt = this.now();
    return [room, peer];
  }

  assignCode(room) {
    let code;
    do {
      code = randomCode();
    } while (this.codes.has(code));
    this.codes.delete(room.code);
    room.code = code;
    room.codeExpiresAt = this.now() + CODE_LIFETIME;
    this.codes.set(code, room);
  }

  limit(action, client) {
    const key = action + " " + client;
    const now = this.now();
    let rate = this.rates.get(key);
    if (!rate || now - rate.startedAt >= RATE_WINDOW) {
      rate = { startedAt: now, count: 0 };
      this.rates.set(key, rate);
    }
    if (++rate.count > RATE_LIMITS[action]) {
      throw new HttpError(429, "too many requests");
    }
  }

  sweep() {
    const now = this.now();
    if (now - this.sweptAt < SWEEP_INTERVAL) {
      return;
    }
    this.sweptAt = now;
    for (const room of [...this.rooms.values()]) {
      if (now - room.seenAt >= HOST_TIMEOUT) {
        this.close(room);
        continue;
      }
      const present = room.peers.filter((peer) => now - peer.seenAt < GUEST_TIMEOUT);
      if (present.length !== room.peers.length) {
        room.peers = present;
        this.store.put(room);
      }
    }
    for (const [key, rate] of this.rates) {
      if (now - rate.startedAt >= RATE_WINDOW) {
        this.rates.delete(key);
      }
    }
  }
}
