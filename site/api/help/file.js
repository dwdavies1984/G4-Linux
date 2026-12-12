// A file on its way, in parts, for a Mac in a session:
//   GET  ?id=&name=&part=N   a part of a file the team is sending it (put)
//   POST ?id=&name=&part=N   a part of a file the team asked it for (get)
// The team's signed message names the file and its SHA-256, which the Mac checks.
import { json, bytes, handle, macSession, store, validName, part, HttpError } from "../../lib/help.js";

function where(q) {
  const id = q.get("id"), name = q.get("name");
  if (!validName(name)) throw new HttpError(400, "bad name");
  return { id, name, part: part(q) };
}

export const GET = handle(async (request) => {
  const f = where(new URL(request.url).searchParams);
  await macSession(request, f.id);
  const stream = await store().get(`files/${f.id}/in/${f.name}/${f.part}`);
  if (!stream) throw new HttpError(404, "no such part");
  return new Response(stream, { headers: { "Content-Type": "application/octet-stream", "Cache-Control": "no-store" } });
});

export const POST = handle(async (request) => {
  const f = where(new URL(request.url).searchParams);
  await macSession(request, f.id);
  await store().put(`files/${f.id}/out/${f.name}/${f.part}`, await bytes(request));
  return json({ ok: true });
});
