const LIFETIME_SECONDS = 2 * 60 * 60; // the game renews 4 minutes before the end

// Relay credentials from Cloudflare, null when they can't be had.
export async function requestTurn(env, request = fetch, now = Date.now) {
  if (!env.TURN_KEY_ID || !env.TURN_KEY_SECRET) {
    console.error("TURN_KEY_ID or TURN_KEY_SECRET is not set");
    return null;
  }
  const expiresAt = now() + LIFETIME_SECONDS * 1000;
  try {
    const response = await request(
      "https://rtc.live.cloudflare.com/v1/turn/keys/" + env.TURN_KEY_ID + "/credentials/generate-ice-servers",
      {
        method: "POST",
        headers: { Authorization: "Bearer " + env.TURN_KEY_SECRET, "Content-Type": "application/json" },
        body: JSON.stringify({ ttl: LIFETIME_SECONDS }),
        signal: AbortSignal.timeout(8000),
      },
    );
    if (!response.ok) {
      console.error("relay credentials: HTTP " + response.status);
      return null;
    }
    const { iceServers } = await response.json();
    for (const server of iceServers) {
      const urls = server.username && server.credential ? [server.urls].flat() : [];
      for (const url of urls) {
        const match = /^turn:([a-z0-9.-]+):(\d+)\?transport=udp$/.exec(url);
        if (match) {
          return { host: match[1], port: Number(match[2]), username: server.username, credential: server.credential, expiresAt };
        }
      }
    }
    console.error("relay credentials: no UDP relay in the answer");
  } catch (error) {
    console.error("relay credentials: " + error);
  }
  return null;
}
