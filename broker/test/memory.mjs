// Thin SQLite adapter for the real SQL statements. No disk and no external services.
import { DatabaseSync } from "node:sqlite";
import { Broker } from "../src/engine.mjs";
import { route } from "../src/http.mjs";
import { privateKeys, token } from "../src/privacy.mjs";

export function memoryStorage() {
  const db = new DatabaseSync(":memory:");
  let alarm = null;
  return {
    sql: {
      exec(sql, ...args) {
        const rows = db.prepare(sql).all(...args.map(x => x instanceof ArrayBuffer ? new Uint8Array(x) : x));
        return { toArray: () => rows };
      },
    },
    transactionSync(fn) {
      db.exec("BEGIN IMMEDIATE");
      try {
        const result = fn();
        db.exec("COMMIT");
        return result;
      } catch (error) {
        db.exec("ROLLBACK");
        throw error;
      }
    },
    async getAlarm() { return alarm; },
    async setAlarm(at) { alarm = at; },
    async trigger(fn) { alarm = null; await fn(); },
    close() { db.close(); },
  };
}

export function fixture({ local = false, key = token(), now = Date.now } = {}) {
  const storage = memoryStorage();
  let keys;
  const getKeys = () => keys ??= privateKeys(key);
  const engine = new Broker(storage, getKeys, local ? ip => ip === "127.0.0.1" : undefined, now);
  const handle = request => route(request, getKeys, (...args) => engine.run(...args));
  return { storage, engine, handle, getKeys };
}
