// GET ?id=&after=N: a Mac in a session asks for its messages from the Nth on (it has
// the first N), and hears whether the team is there.
import { db, json, handle, macSession } from "../../lib/help.js";

export const GET = handle(async (request) => {
  const q = new URL(request.url).searchParams;
  const id = q.get("id"), after = Math.max(0, Math.floor(Number(q.get("after")) || 0));
  const meta = await macSession(request, id);
  const r = db(), now = Date.now();
  if (now - Number(meta.lastSeen) > 20000) await r.hset(`help:s:${id}`, { lastSeen: now });
  const messages = (await r.lrange(`help:s:${id}:msg`, after, -1)) || [];
  return json({
    status: meta.status, ended: meta.status === "ended", expires: Number(meta.expires),
    teamSeen: Number(meta.teamSeen) || 0, now, messages,
  });
});
