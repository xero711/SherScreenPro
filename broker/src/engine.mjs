import { description } from "./sdp.mjs";
import { canonicalToken, roomCode, token } from "./privacy.mjs";
import { RoomStore } from "./store.mjs";

export class Broker {
  constructor(storage, getKeys, allowed, now = Date.now) {
    this.store = new RoomStore(storage);
    this.storage = storage;
    this.getKeys = getKeys;
    this.allowed = allowed;
    this.now = now;
  }
  async schedule() {
    if (await this.storage.getAlarm() === null) await this.storage.setAlarm(this.now() + 15000);
  }
  async alarm() {
    if (this.store.cleanup(this.now())) await this.storage.setAlarm(this.now() + 15000);
  }
  async run(action, source, bearer, body) {
    const hidden = { status: 404 };
    if (!canonicalToken(source)) return hidden;
    if (!this.store.allow(action, source, this.now())) return { status: 429 };
    await this.schedule();
    const keys = await this.getKeys();
    if (action === "create") {
      if (!description(body, true, this.allowed)) return { status: 400 };
      const secret = token();
      const host = await keys.tag("host", secret);
      const sealed = await keys.seal("offer:" + host, body);
      const choices = Array.from({ length: 8 }, roomCode);
      const ids = await Promise.all(choices.map(code => keys.tag("code", code)));
      const selected = this.store.create(ids, host, sealed, this.now());
      if (selected < 0) return { status: 503 };
      return { status: 201, value: choices[selected] + " " + secret };
    }
    if (action === "offer") {
      if (!/^[0-9]{4}$/.test(body)) return hidden;
      const secret = token();
      const guest = await keys.tag("guest", secret);
      const code = await keys.tag("code", body);
      const room = this.store.reserve(code, guest, this.now());
      if (!room) return hidden;
      const offer = await keys.open("offer:" + room.host, room.offer);
      // WebCrypto yields: cancellation, expiry or a replacement lease may
      // have won while this candidate's ciphertext was being authenticated.
      if (!description(offer, true, this.allowed) ||
          !this.store.stillReserved(code, room.host, guest, this.now())) return hidden;
      return { status: 200, value: secret + "\n" + offer };
    }
    if (!canonicalToken(bearer)) return hidden;
    if (action === "release") {
      // Guest-only, conditional removal. If a concurrent answer committed
      // first the room is consumed permanently, not returned to circulation.
      const guest = await keys.tag("guest", bearer);
      return this.store.release(guest, this.now()) ? { status: 204 } : hidden;
    }
    if (action === "submit") {
      if (!description(body, false, this.allowed)) return { status: 400 };
      const guest = await keys.tag("guest", bearer);
      const answer = await keys.seal("answer:" + guest, body);
      return this.store.answer(guest, answer, this.now()) ? { status: 204 } : hidden;
    }
    const host = await keys.tag("host", bearer);
    if (action === "delete") return this.store.remove(host, this.now()) ? { status: 204 } : hidden;
    if (action !== "poll") return hidden;
    const room = this.store.poll(host, this.now());
    if (!room) return hidden;
    if (!room.answer) return { status: 204 };
    const answer = await keys.open("answer:" + room.guest, room.answer);
    if (!description(answer, false, this.allowed) || !this.store.poll(host, this.now())) return hidden;
    return { status: 200, value: answer };
  }
}
