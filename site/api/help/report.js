// POST: a Mac sends a hardware report, and the answers to Help Improve G4 Linux's
// checks. Kept in a private Blob store for the G4 Linux team; nothing about the sender
// (such as their address) is kept with it.
import crypto from "node:crypto";
import { json, body, handle, machine, limited, store } from "../../lib/help.js";

export const POST = handle(async (request) => {
  await limited("reports", 30, 60);
  const b = await body(request, 1024 * 1024);
  const answers = {};
  for (const [k, v] of Object.entries(b.answers || {}).slice(0, 40))
    answers[String(k).slice(0, 40)] = String(v).slice(0, 600);
  const id = `R-${new Date().toISOString().slice(0, 10)}-${crypto.randomBytes(4).toString("hex")}`;
  const report = { id, received: new Date().toISOString(), ...machine(b), answers, report: String(b.report || "").slice(0, 900 * 1024) };
  await store().put(`reports/${id.slice(2, 12)}/${id}.json`, JSON.stringify(report), "application/json");
  return json({ id });
});
