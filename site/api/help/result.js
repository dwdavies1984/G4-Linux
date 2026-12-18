// POST {id, seq, exit, stdout, stderr, ms}: what came of a message the Mac acted on.
import { db, json, body, handle, macSession, sessionTtl } from "../../lib/help.js";

export const POST = handle(async (request) => {
  const b = await body(request, 600 * 1024);
  const meta = await macSession(request, b.id);
  const clip = (s) => (typeof s === "string" ? s.slice(-256 * 1024) : "");
  const out = { seq: Number(b.seq), exit: Number(b.exit), ms: Number(b.ms) || 0, stdout: clip(b.stdout), stderr: clip(b.stderr), at: Date.now() };
  const r = db();
  await r.hset(`help:s:${b.id}:out`, { [String(out.seq)]: out });
  await r.expire(`help:s:${b.id}:out`, sessionTtl(meta));
  return json({ ok: true });
});
