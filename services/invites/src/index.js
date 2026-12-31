import { DurableObject } from "cloudflare:workers";
import { InviteService } from "./service.js";
import { requestTurn } from "./turn.js";

const BODY_LIMIT = 4096;

function reply(status, body) {
  // the console only reads plain bodies
  return new Response(JSON.stringify(body), {
    status,
    headers: { "Content-Type": "application/json", "Cache-Control": "no-store, no-transform" },
  });
}

// IPv6 users own a whole /64, so it counts as one client
function clientKey(request) {
  const address = request.headers.get("CF-Connecting-IP") || "unknown";
  if (!address.includes(":")) {
    return address;
  }
  const [head, tail = ""] = address.split("::");
  const groups = head.split(":").filter(Boolean);
  const rest = tail.split(":").filter(Boolean);
  while (address.includes("::") && groups.length + rest.length < 8) {
    groups.push("0");
  }
  return groups.concat(rest).slice(0, 4).join(":");
}

export class InviteRooms extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    ctx.blockConcurrencyWhile(async () => {
      const rooms = await ctx.storage.list({ prefix: "room:" });
      this.service = new InviteService({
        rooms: [...rooms.values()],
        turn: () => requestTurn(env),
        store: {
          put: (room) => ctx.storage.put("room:" + room.id, room),
          remove: (id) => ctx.storage.delete("room:" + id),
        },
      });
    });
  }

  handle(request) {
    return this.service.handle(request);
  }
}

export default {
  async fetch(request, env) {
    const { pathname } = new URL(request.url);
    if (pathname === "/") {
      return reply(200, { service: "numc3ds-invites", relay: Boolean(env.TURN_KEY_ID && env.TURN_KEY_SECRET) });
    }
    if (!pathname.startsWith("/v1/")) {
      return reply(404, { error: "no such address" });
    }
    let body = {};
    if (request.method === "POST") {
      const text = Number(request.headers.get("Content-Length")) > BODY_LIMIT ? null : await request.text();
      try {
        body = text !== null && text.length <= BODY_LIMIT ? JSON.parse(text) : null;
      } catch {
        body = null;
      }
      if (!body || typeof body !== "object" || Array.isArray(body)) {
        return reply(400, { error: "invalid body" });
      }
    }
    const authorization = request.headers.get("Authorization") || "";
    const rooms = env.ROOMS.get(env.ROOMS.idFromName("rooms"));
    const result = await rooms.handle({
      method: request.method,
      path: pathname,
      token: authorization.startsWith("Bearer ") ? authorization.slice(7) : "",
      client: clientKey(request),
      body,
    });
    return reply(result.status, result.body);
  },
};
