// The G4 Linux team's side (scripts/g4-remote.mjs), with the maintainer's token:
//   GET  ?op=sessions                          the sessions running now
//   POST ?op=reserve {id}                      the next message's number, to sign
//   POST ?op=send {id, seq, type, payload, sig}   a signed message: run, note, put or get
//   GET  ?op=result&id=&seq=                   what came of it, once the Mac has said
//   POST ?op=end {id}                          end a session
//   POST ?op=put&id=&name=&part=N  (bytes)     a part of a file for the Mac
//   GET  ?op=fetch&id=&name=&part=N            a part of a file from the Mac
//   GET  ?op=reports                           the reports received
//   GET  ?op=report&path=                      one of them
import { db, json, body, bytes, handle, maintainer, session, store, validName, part, MAX_SESSION_SECONDS, sessionTtl, HttpError } from "../../lib/help.js";

const TYPES = ["run", "note", "put", "get"];

// The Mac shows its owner whether the team is there: when it last heard from them.
async function seen(meta) {
  const now = Date.now();
  if (now - Number(meta.teamSeen) > 10000) await db().hset(`help:s:${meta.id}`, { teamSeen: now });
}

export const GET = handle(async (request) => {
  maintainer(request);
  const q = new URL(request.url).searchParams;
  const r = db();
  switch (q.get("op")) {
    case "sessions": {
      await r.zremrangebyscore("help:sessions", 0, Date.now() - MAX_SESSION_SECONDS * 1000);
      const ids = await r.zrange("help:sessions", 0, -1);
      const sessions = [];
      for (const id of ids) {
        const m = await r.hgetall(`help:s:${id}`);
        if (m && m.id) {
          delete m.secretHash;
          sessions.push(m);
        }
      }
      return json({ sessions });
    }
    case "result": {
      const meta = await session(q.get("id"));
      await seen(meta);
      const out = await r.hget(`help:s:${meta.id}:out`, String(Number(q.get("seq"))));
      return out ? json(out) : json({ pending: true }, 202);
    }
    case "fetch": {
      const meta = await session(q.get("id"));
      if (!validName(q.get("name"))) throw new HttpError(400, "bad name");
      const stream = await store().get(`files/${meta.id}/out/${q.get("name")}/${part(q)}`);
      if (!stream) throw new HttpError(404, "no such part");
      return new Response(stream, { headers: { "Content-Type": "application/octet-stream", "Cache-Control": "no-store" } });
    }
    case "reports":
      return json({ reports: await store().list("reports/") });
    case "report": {
      const path = q.get("path") || "";
      if (!/^reports\/[0-9-]+\/R-[0-9-]+-[0-9a-f]+\.json$/.test(path)) throw new HttpError(400, "not a report");
      const stream = await store().get(path);
      if (!stream) throw new HttpError(404, "no such report");
      return new Response(stream, { headers: { "Content-Type": "application/json", "Cache-Control": "no-store" } });
    }
  }
  throw new HttpError(400, "unknown op");
});

export const POST = handle(async (request) => {
  maintainer(request);
  const q = new URL(request.url).searchParams;
  const op = q.get("op");
  const r = db();
  if (op === "put") {
    const meta = await session(q.get("id"));
    if (!validName(q.get("name"))) throw new HttpError(400, "bad name");
    await store().put(`files/${meta.id}/in/${q.get("name")}/${part(q)}`, await bytes(request));
    await seen(meta);
    return json({ ok: true });
  }
  const b = await body(request, 128 * 1024);
  const meta = await session(b.id);
  await seen(meta);
  const key = `help:s:${meta.id}`;
  switch (op) {
    case "reserve": {
      const seq = await r.incr(`${key}:seq`);
      await r.expire(`${key}:seq`, sessionTtl(meta));
      return json({ seq });
    }
    case "send": {
      if (!TYPES.includes(b.type)) throw new HttpError(400, `type: ${TYPES.join(", ")}`);
      if (typeof b.payload !== "string" || typeof b.sig !== "string") throw new HttpError(400, "payload and sig");
      if (b.payload.length > 96 * 1024) throw new HttpError(413, "too large: send a file with put");
      const m = { seq: Number(b.seq), type: b.type, payload: b.payload, sig: b.sig.slice(0, 200), at: Date.now() };
      await r.rpush(`${key}:msg`, m);
      await r.expire(`${key}:msg`, sessionTtl(meta));
      if (meta.status === "waiting") await r.hset(key, { status: "working" });
      return json({ ok: true });
    }
    case "end":
      await r.hset(key, { status: "ended" });
      return json({ ok: true });
  }
  throw new HttpError(400, "unknown op");
});
