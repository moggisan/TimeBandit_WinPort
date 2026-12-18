// Time Bandit relay: lets players without port forwarding play network games.
//
// A "room" is one Durable Object. The host opens  wss://<worker>/room/<CODE>?role=host
// and joiners open                                wss://<worker>/room/<CODE>?role=join
// (a host gets a fresh code from GET /new).
//
// Every WebSocket message carries one or more game messages (the game's own framing:
// type u8, length u16 LE, payload), batched to keep the message count down. Messages between the room and the HOST have one
// extra byte in front: the joiner slot (0-2) the message is to or from. Slot 0xFF from
// the host means "every joiner". The room also tells the host about joiners coming and
// going with [slot, 0xFE] (joined) and [slot, 0xFD] (left).
const JOINED = 0xfe, LEFT = 0xfd, ALL = 0xff, SLOTS = 3;
const CODE_CHARS = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   // no 0/O or 1/I

export default {
  async fetch(req, env) {
    const url = new URL(req.url);
    if (url.pathname === "/new") {
      let code = "";
      const r = crypto.getRandomValues(new Uint8Array(5));
      for (const b of r) code += CODE_CHARS[b % CODE_CHARS.length];
      return new Response(code, { headers: { "content-type": "text/plain" } });
    }
    const m = url.pathname.match(/^\/room\/([A-Z0-9]{4,8})$/);
    if (!m) return new Response("Time Bandit relay", { status: 404 });
    if (req.headers.get("Upgrade") !== "websocket") return new Response("expected a WebSocket", { status: 426 });
    const stub = env.ROOMS.get(env.ROOMS.idFromName(m[1]));
    return stub.fetch(req);
  },
};

export class Room {
  constructor(state, env) { this.state = state; this.env = env; }

  // who is connected, from the tags given when each socket was accepted
  host() { return this.state.getWebSockets("host")[0]; }
  joiner(slot) { return this.state.getWebSockets("j" + slot)[0]; }

  // a login for Cloudflare's TURN relay, so the game itself can go over UDP; the WebSocket then only
  // introduces the players. Sent to each socket as 0xFC "TURN" "host:port\nuser\npass" (empty: none)
  async turnLogin() {
    if (this.env.TURN_STATIC) return this.env.TURN_STATIC;               // local tests
    if (!this.env.TURN_KEY_ID || !this.env.TURN_KEY_TOKEN) return "";
    try {
      const r = await fetch(`https://rtc.live.cloudflare.com/v1/turn/keys/${this.env.TURN_KEY_ID}/credentials/generate-ice-servers`, {
        method: "POST",
        headers: { Authorization: `Bearer ${this.env.TURN_KEY_TOKEN}`, "Content-Type": "application/json" },
        body: JSON.stringify({ ttl: 43200 }),
      });
      if (!r.ok) return "";
      const j = await r.json();
      const list = Array.isArray(j.iceServers) ? j.iceServers : [j.iceServers];
      for (const s of list) {
        if (!s || !s.username) continue;
        for (const u of [].concat(s.urls || [])) {
          const m = /^turn:([^:?]+):(\d+)\?transport=udp$/.exec(u);
          if (m) return `${m[1]}:${m[2]}\n${s.username}\n${s.credential}`;
        }
      }
    } catch (e) {}
    return "";
  }
  sendLogin(ws, login) {
    const t = new TextEncoder().encode(login);
    const out = new Uint8Array(5 + t.length); out.set([0xfc, 84, 85, 82, 78]); out.set(t, 5);
    ws.send(out);
  }

  async fetch(req) {
    const role = new URL(req.url).searchParams.get("role");
    const login = await this.turnLogin();
    const pair = new WebSocketPair();
    const [client, server] = Object.values(pair);
    if (role === "host") {
      if (this.host()) return new Response("this room already has a host", { status: 409 });
      this.state.acceptWebSocket(server, ["host"]);
      this.sendLogin(server, login);
    } else {
      if (!this.host()) return new Response("no game in this room", { status: 404 });
      let slot = -1;
      for (let s = 0; s < SLOTS; s++) if (!this.joiner(s)) { slot = s; break; }
      if (slot < 0) return new Response("room full", { status: 409 });
      this.state.acceptWebSocket(server, ["j" + slot]);
      this.sendLogin(server, login);
      this.host().send(new Uint8Array([slot, JOINED]));
    }
    return new Response(null, { status: 101, webSocket: client });
  }

  slotOf(ws) {
    const t = this.state.getTags(ws)[0];
    return t === "host" ? -1 : Number(t.slice(1));
  }

  async webSocketMessage(ws, msg) {
    if (typeof msg === "string") return;
    const data = new Uint8Array(msg);
    const slot = this.slotOf(ws);
    if (slot < 0) {                                   // host -> one joiner or all of them
      if (data.length < 2) return;
      const body = data.subarray(1);
      if (data[0] === ALL) { for (let s = 0; s < SLOTS; s++) this.joiner(s)?.send(body); }
      else this.joiner(data[0])?.send(body);
    } else {                                          // joiner -> host, tagged with its slot
      const out = new Uint8Array(data.length + 1);
      out[0] = slot; out.set(data, 1);
      this.host()?.send(out);
      // controller inputs (type 3) and sync checks (type 4) also go straight to the other
      // joiners, so they don't wait for the host to pass them on
      const fwd = [];
      for (let o = 0; o + 3 <= data.length; ) {
        const n = 3 + (data[o + 1] | data[o + 2] << 8);
        if (data[o] === 3 || data[o] === 4) fwd.push(data.subarray(o, o + n));
        o += n;
      }
      if (fwd.length) {
        let len = 0; for (const f of fwd) len += f.length;
        const body = new Uint8Array(len); let p = 0; for (const f of fwd) { body.set(f, p); p += f.length; }
        for (let s = 0; s < SLOTS; s++) if (s !== slot) this.joiner(s)?.send(body);
      }
    }
  }

  async webSocketClose(ws) { this.gone(ws); }
  async webSocketError(ws) { this.gone(ws); }
  gone(ws) {
    const slot = this.slotOf(ws);
    try { ws.close(1000, "bye"); } catch (e) {}
    if (slot < 0) {                                   // host left: the game is over for everyone
      for (let s = 0; s < SLOTS; s++) { try { this.joiner(s)?.close(1000, "host left"); } catch (e) {} }
    } else this.host()?.send(new Uint8Array([slot, LEFT]));
  }
}
