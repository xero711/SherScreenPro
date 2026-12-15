import { DurableObject } from "cloudflare:workers";
import { Broker } from "./engine.mjs";
import { privateKeys } from "./privacy.mjs";
import { route, response } from "./http.mjs";

export class Rendezvous extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    let keys;
    this.broker = new Broker(ctx.storage, () => keys ??= privateKeys(env.BROKER_KEY));
  }
  async dispatch(action, source, bearer, body) {
    try {
      return await this.broker.run(action, source, bearer, body);
    } catch {
      return { status: 503 };
    }
  }
  async alarm() {
    try {
      await this.broker.alarm();
    } catch {
      // Sanitized failure only; Cloudflare retries alarm handler failures.
      throw new Error("broker cleanup failed");
    }
  }
}

export default {
  async fetch(request, env) {
    if (!request.cf) return response(403);
    return route(request, () => privateKeys(env.BROKER_KEY), (action, source, bearer, body) =>
      env.ROOMS.getByName("rendezvous-v5").dispatch(action, source, bearer, body));
  },
};
