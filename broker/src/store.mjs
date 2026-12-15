// Every write that decides a race occurs synchronously in one SQLite-backed
// Durable Object transaction; network I/O and WebCrypto stay outside.
export const TTL = 120000, LEASE = 45000, COOLDOWN = 120000;
const limits = new Map([
  ["create", [5, 24, TTL]], ["offer", [5, 20, TTL]], ["submit", [8, 40, TTL]],
  ["poll", [60, 400, 10000]], ["delete", [12, 48, TTL]], ["release", [5, 20, TTL]],
]);

export class RoomStore {
  constructor(storage) {
    this.storage = storage;
    this.sql = storage.sql;
    this.sql.exec("CREATE TABLE IF NOT EXISTS rooms (" +
      "code TEXT PRIMARY KEY, host TEXT UNIQUE, guest TEXT UNIQUE, expires INTEGER NOT NULL," +
      "lease INTEGER NOT NULL DEFAULT 0, forget_at INTEGER NOT NULL, offer BLOB, answer BLOB)");
    this.sql.exec("CREATE TABLE IF NOT EXISTS quota (" +
      "scope TEXT PRIMARY KEY, times TEXT NOT NULL, until_ms INTEGER NOT NULL)");
  }
  row(sql, ...args) { return this.sql.exec(sql, ...args).toArray()[0]; }
  // No caller address, bearer, raw code or clear description is written.
  sweep(now) {
    this.sql.exec("DELETE FROM rooms WHERE forget_at <= ?", now);
    this.sql.exec("UPDATE rooms SET host=NULL,guest=NULL,offer=NULL,answer=NULL,lease=0 " +
      "WHERE expires <= ? AND host IS NOT NULL", now);
    this.sql.exec("UPDATE rooms SET guest=NULL,lease=0 WHERE guest IS NOT NULL " +
      "AND answer IS NULL AND lease <= ?", now);
    this.sql.exec("DELETE FROM quota WHERE until_ms <= ?", now);
  }
  cleanup(now) {
    return this.storage.transactionSync(() => {
      this.sweep(now);
      return Boolean(this.row("SELECT 1 FROM rooms LIMIT 1") || this.row("SELECT 1 FROM quota LIMIT 1"));
    });
  }
  allow(action, source, now) {
    if (!limits.has(action)) return false;
    const [personal, shared, period] = limits.get(action);
    return this.storage.transactionSync(() => {
      // Exact rolling windows, not fixed buckets. A saturated global budget
      // does not allocate any new source rows. The arrays are bounded.
      const windows = [];
      for (const [scope, limit] of [[action, shared], [action + ":" + source, personal]]) {
        const row = this.row("SELECT times FROM quota WHERE scope=?", scope);
        const times = row ? JSON.parse(row.times).filter(t => t > now - period) : [];
        if (times.length >= limit) return false;
        times.push(now);
        windows.push([scope, JSON.stringify(times)]);
      }
      for (const [scope, times] of windows) {
        this.sql.exec("INSERT INTO quota(scope,times,until_ms) VALUES (?,?,?) " +
          "ON CONFLICT(scope) DO UPDATE SET times=excluded.times,until_ms=excluded.until_ms",
          scope, times, now + period);
      }
      return true;
    });
  }
  create(codes, host, offer, now) {
    return this.storage.transactionSync(() => {
      this.sweep(now);
      for (let i = 0; i < codes.length; ++i) {
        if (this.row("SELECT 1 FROM rooms WHERE code=?", codes[i])) continue;
        this.sql.exec("INSERT INTO rooms(code,host,expires,forget_at,offer) VALUES (?,?,?,?,?)",
          codes[i], host, now + TTL, now + TTL + COOLDOWN, offer);
        return i;
      }
      return -1;
    });
  }
  reserve(code, guest, now) {
    return this.storage.transactionSync(() => {
      const room = this.row("SELECT host,offer,expires FROM rooms WHERE code=? AND expires>? " +
        "AND offer IS NOT NULL AND answer IS NULL AND lease<=?", code, now, now);
      if (!room) return null;
      this.sql.exec("UPDATE rooms SET guest=?,lease=? WHERE code=?", guest, Math.min(now + LEASE, room.expires), code);
      return room;
    });
  }
  stillReserved(code, host, guest, now) {
    return Boolean(this.row("SELECT 1 FROM rooms WHERE code=? AND host=? AND guest=? " +
      "AND lease>? AND expires>? AND offer IS NOT NULL AND answer IS NULL",
      code, host, guest, now, now));
  }
  release(guest, now) {
    // Do not change absolute expiry, cooldown, offer or any quota. The
    // current unexpired reservation must match and no answer may exist.
    return this.storage.transactionSync(() => {
      if (!this.row("SELECT 1 FROM rooms WHERE guest=? AND lease>? AND expires>? " +
          "AND host IS NOT NULL AND offer IS NOT NULL AND answer IS NULL", guest, now, now)) return false;
      this.sql.exec("UPDATE rooms SET guest=NULL,lease=0 WHERE guest=?", guest);
      return true;
    });
  }
  answer(guest, value, now) {
    return this.storage.transactionSync(() => {
      if (!this.row("SELECT 1 FROM rooms WHERE guest=? AND lease>? AND expires>? " +
          "AND offer IS NOT NULL AND answer IS NULL", guest, now, now)) return false;
      this.sql.exec("UPDATE rooms SET answer=?,offer=NULL,lease=0 WHERE guest=?", value, guest);
      return true;
    });
  }
  poll(host, now) {
    // Re-readable until DELETE or expiry, so a lost HTTPS response can be retried.
    return this.row("SELECT guest,answer FROM rooms WHERE host=? AND expires>?", host, now);
  }
  remove(host, now) {
    return this.storage.transactionSync(() => {
      if (!this.row("SELECT 1 FROM rooms WHERE host=? AND expires>?", host, now)) return false;
      this.sql.exec("UPDATE rooms SET host=NULL,guest=NULL,offer=NULL,answer=NULL,lease=0 WHERE host=?", host);
      return true;
    });
  }
}
