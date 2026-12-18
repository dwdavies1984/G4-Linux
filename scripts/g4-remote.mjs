#!/usr/bin/env node
// g4-remote: the G4 Linux team's side of a remote help session (the Mac's side is
// g4-help-agent, which its owner starts from Help Improve G4 Linux).
//
//   g4-remote sessions                     the sessions running now
//   g4-remote wait                         wait for a new one to start, and use it
//   g4-remote use ID                       work with session ID from now on
//   g4-remote run [ID] [--timeout S] 'COMMAND'  run it on the Mac, as root (3 minutes, or S
//                                          seconds); prints its output
//   Long jobs: setsid -f nohup CMD > FILE 2>&1, then poll FILE (a running command holds the session).
//   g4-remote note [ID] found|fixed|info TEXT    show TEXT to the Mac's owner
//   g4-remote put [ID] FILE DEST [MODE]    copy FILE to DEST on the Mac
//   g4-remote get [ID] PATH FILE           copy PATH on the Mac to FILE here
//   g4-remote end [ID]                     end the session
//   g4-remote reports                      the reports Macs have sent
//   g4-remote report PATH                  one of them
//
// Every message is signed with the team's key (help-key.pem, Ed25519): a Mac acts on
// nothing that isn't. The website knows the team by the maintainer's token
// (maintainer-token). Both are in ~/.config/g4linux-help (G4_HELP_DIR); G4_HELP_BASE
// overrides the website's address.
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

const DIR = process.env.G4_HELP_DIR || path.join(os.homedir(), ".config/g4linux-help");
const BASE = (process.env.G4_HELP_BASE || "https://g4linux.com/api/help").replace(/\/$/, "");
const TOKEN = fs.readFileSync(path.join(DIR, "maintainer-token"), "utf8").trim();
const KEY = crypto.createPrivateKey(fs.readFileSync(path.join(DIR, "help-key.pem")));
const CURRENT = path.join(DIR, "current");
const PART = 3 * 1024 * 1024;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function call(method, op, { query = {}, body, raw } = {}) {
  const url = new URL(`${BASE}/admin`);
  url.searchParams.set("op", op);
  for (const [k, v] of Object.entries(query)) url.searchParams.set(k, String(v));
  const r = await fetch(url, {
    method,
    headers: { Authorization: `Bearer ${TOKEN}`, "Content-Type": raw ? "application/octet-stream" : "application/json" },
    body: raw ?? (body ? JSON.stringify(body) : undefined),
  });
  if (op === "fetch" && r.ok) return { status: r.status, data: Buffer.from(await r.arrayBuffer()) };
  const text = await r.text();
  if (!r.ok && r.status !== 202) throw new Error(`${op}: ${r.status} ${text}`);
  return { status: r.status, data: text ? JSON.parse(text) : {} };
}

async function send(id, type, payload) {
  const { data } = await call("POST", "reserve", { body: { id } });
  const msg = Buffer.concat([Buffer.from(`g4-help\n${id}\n${data.seq}\n${type}\n`), Buffer.from(payload)]);
  const sig = crypto.sign(null, msg, KEY).toString("base64");
  await call("POST", "send", { body: { id, seq: data.seq, type, payload, sig } });
  return data.seq;
}

// What came of message seq: the Mac asks every two seconds, and a command may run
// for up to fifteen minutes.
async function result(id, seq) {
  for (const deadline = Date.now() + 16 * 60 * 1000; Date.now() < deadline; ) {
    await sleep(1500);
    const { status, data } = await call("GET", "result", { query: { id, seq } });
    if (status === 200) return data;
  }
  throw new Error("no answer from the Mac");
}

// The session: named first, or the one in use.
function session(args) {
  if (/^G4-[2-9A-Z]{4}-[2-9A-Z]{4}$/.test(args[0] || "")) return [args[0], args.slice(1)];
  if (fs.existsSync(CURRENT)) return [fs.readFileSync(CURRENT, "utf8").trim(), args];
  throw new Error("which session? (g4-remote use ID, or g4-remote wait)");
}
const fileName = (p) => `${path.basename(p).replace(/[^A-Za-z0-9._-]/g, "_").replace(/^\.+/, "")}-${Date.now()}`.slice(-80);

const [cmd, ...rest] = process.argv.slice(2);
switch (cmd) {
  case "sessions": {
    const { data } = await call("GET", "sessions");
    if (!data.sessions.length) console.log("No sessions.");
    for (const s of data.sessions) {
      const seen = Math.round((Date.now() - s.lastSeen) / 1000);
      console.log(`${s.id}  ${String(s.status).padEnd(8)} ${s.model} (${s.name || "?"}), G4 Linux ${s.version} ${s.edition}, seen ${seen}s ago`);
    }
    break;
  }
  case "wait": {
    const known = new Set((await call("GET", "sessions")).data.sessions.map((s) => s.id));
    console.error("Waiting for a session to start...");
    for (;;) {
      const fresh = (await call("GET", "sessions")).data.sessions.filter((s) => !known.has(s.id));
      if (fresh.length) {
        fs.writeFileSync(CURRENT, fresh[0].id + "\n", { mode: 0o600 });
        console.log(`${fresh[0].id}  ${fresh[0].model} (${fresh[0].name || "?"}), G4 Linux ${fresh[0].version} ${fresh[0].edition}`);
        break;
      }
      await sleep(5000);
    }
    break;
  }
  case "use":
    fs.writeFileSync(CURRENT, rest[0] + "\n", { mode: 0o600 });
    break;
  case "run": {
    // --timeout SECONDS: let the command run longer than the Mac's 3 minutes (an hour at most)
    let limit = null;
    const ti = rest.indexOf("--timeout");
    if (ti >= 0) { limit = parseInt(rest[ti + 1], 10); rest.splice(ti, 2); }
    let [id, [command]] = session(rest);
    if (limit) command = `# timeout=${limit}\n` + command;
    const out = await result(id, await send(id, "run", command));
    process.stdout.write(out.stdout);
    process.stderr.write(out.stderr);
    process.exitCode = out.exit;
    break;
  }
  case "note": {
    const [id, [kind, ...text]] = session(rest);
    if (!["found", "fixed", "info"].includes(kind)) throw new Error("note [ID] found|fixed|info TEXT");
    await send(id, "note", JSON.stringify({ kind, text: text.join(" ") }));
    break;
  }
  case "put": {
    const [id, [file, dest, mode = "644"]] = session(rest);
    const bytes = fs.readFileSync(file), name = fileName(file);
    const parts = Math.max(1, Math.ceil(bytes.length / PART));
    for (let i = 0; i < parts; i++)
      await call("POST", "put", { query: { id, name, part: i }, raw: bytes.subarray(i * PART, (i + 1) * PART) });
    const sha256 = crypto.createHash("sha256").update(bytes).digest("hex");
    const out = await result(id, await send(id, "put", JSON.stringify({ name, parts, sha256, dest, mode })));
    process.stdout.write(out.stdout);
    process.stderr.write(out.stderr);
    process.exitCode = out.exit;
    break;
  }
  case "get": {
    const [id, [remote, file]] = session(rest);
    const name = fileName(remote);
    const out = await result(id, await send(id, "get", JSON.stringify({ path: remote, name })));
    if (out.exit) {
      process.stderr.write(out.stderr);
      process.exitCode = out.exit;
      break;
    }
    const info = JSON.parse(out.stdout), chunks = [];
    for (let i = 0; i < info.parts; i++) chunks.push((await call("GET", "fetch", { query: { id, name, part: i } })).data);
    const bytes = Buffer.concat(chunks);
    if (crypto.createHash("sha256").update(bytes).digest("hex") !== info.sha256) throw new Error("the file arrived damaged");
    fs.writeFileSync(file, bytes);
    console.log(`${file}: ${bytes.length} bytes`);
    break;
  }
  case "end": {
    const [id] = session(rest);
    await call("POST", "end", { body: { id } });
    break;
  }
  case "reports": {
    const { data } = await call("GET", "reports");
    for (const r of data.reports) console.log(`${r.path}  ${r.size} bytes  ${r.at}`);
    break;
  }
  case "report": {
    const { data } = await call("GET", "report", { query: { path: rest[0] } });
    console.log(JSON.stringify(data, null, 1));
    break;
  }
  default:
    console.error(fs.readFileSync(new URL(import.meta.url), "utf8").split("\n").slice(1, 21).join("\n").replace(/^\/\/ ?/gm, ""));
    process.exitCode = 2;
}
