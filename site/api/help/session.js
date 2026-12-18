// POST: a Mac starts a help session (its owner pressed Start). DELETE ?id=: it ends it.
import { db, json, body, handle, sessionId, secret, hash, machine, macSession, forget, limited, sessionSeconds, HttpError } from "../../lib/help.js";

export const POST = handle(async (request) => {
  await limited("sessions", 30, 3600);
  const b = await body(request, 4096);
  const r = db();
  const s = secret(), now = Date.now(), seconds = sessionSeconds(b);
  for (let tries = 0; tries < 5; tries++) {
    const id = sessionId(), key = `help:s:${id}`;
    if (!(await r.hsetnx(key, "id", id))) continue;
    const expires = now + seconds * 1000;
    await r.hset(key, { secretHash: hash(s), created: now, expires, lastSeen: now, teamSeen: 0, status: "waiting", ...machine(b) });
    await r.expire(key, seconds);
    await r.zadd("help:sessions", { score: now, member: id });
    return json({ id, secret: s, expires });
  }
  throw new HttpError(503, "try again");
});

export const DELETE = handle(async (request) => {
  const id = new URL(request.url).searchParams.get("id");
  await macSession(request, id);
  await forget(id);
  return json({ ended: true });
});
