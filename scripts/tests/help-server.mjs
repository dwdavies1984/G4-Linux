#!/usr/bin/env node
// A local copy of G4 Linux's help service, to test it end to end without the website:
// site/api/help/* served as they are on Vercel, with a small stand-in for Upstash's
// Redis REST API (the real client talks to it) and a folder for the Blob store.
//
//   node scripts/tests/help-server.mjs PORT FILES_DIR      (G4_HELP_MAINTAINER_TOKEN set)
import fs from "node:fs";
import http from "node:http";
import path from "node:path";
import { Readable } from "node:stream";
import { fileURLToPath } from "node:url";

const [port = "8098", dir = "/tmp/g4-help-files"] = process.argv.slice(2);
const site = path.join(path.dirname(fileURLToPath(import.meta.url)), "../../site");

// ---- Redis, as Upstash's REST API serves it: POST [command, ...args] -> {result} ----
const data = new Map(), expiry = new Map();
const live = (k) => {
  if (expiry.has(k) && expiry.get(k) <= Date.now()) {
    data.delete(k);
    expiry.delete(k);
  }
  return data.get(k);
};
const S = (v) => String(v);
function command([name, ...a]) {
  const c = name.toLowerCase(), k = a[0];
  switch (c) {
    case "get": { const v = live(k); return v === undefined ? null : v; }
    case "set": {
      const opts = a.slice(2).map((x) => S(x).toLowerCase());
      if (opts.includes("nx") && live(k) !== undefined) return null;
      if (!opts.includes("keepttl")) expiry.delete(k);
      data.set(k, S(a[1]));
      const ex = opts.indexOf("ex");
      if (ex >= 0) expiry.set(k, Date.now() + Number(a[2 + ex + 1]) * 1000);
      return "OK";
    }
    case "del": { let n = 0; for (const x of a) if (live(x) !== undefined) { data.delete(x); expiry.delete(x); n++; } return n; }
    case "incr": { const v = Number(live(k) ?? 0) + 1; data.set(k, S(v)); return v; }
    case "expire": { if (live(k) === undefined) return 0; expiry.set(k, Date.now() + Number(a[1]) * 1000); return 1; }
    case "hset": {
      const h = live(k) ?? new Map(); let n = 0;
      for (let i = 1; i < a.length; i += 2) { if (!h.has(S(a[i]))) n++; h.set(S(a[i]), S(a[i + 1])); }
      data.set(k, h); return n;
    }
    case "hsetnx": {
      const h = live(k) ?? new Map();
      if (h.has(S(a[1]))) return 0;
      h.set(S(a[1]), S(a[2])); data.set(k, h); return 1;
    }
    case "hget": { const h = live(k); return h && h.has(S(a[1])) ? h.get(S(a[1])) : null; }
    case "hgetall": { const h = live(k); return h ? [...h].flat() : []; }
    case "rpush": { const l = live(k) ?? []; l.push(...a.slice(1).map(S)); data.set(k, l); return l.length; }
    case "lrange": {
      const l = live(k) ?? []; let [s, e] = [Number(a[1]), Number(a[2])];
      if (s < 0) s = Math.max(0, l.length + s); if (e < 0) e = l.length + e;
      return l.slice(s, e + 1);
    }
    case "zadd": {
      const z = live(k) ?? new Map(); let n = 0;
      for (let i = 1; i < a.length; i += 2) { if (!z.has(S(a[i + 1]))) n++; z.set(S(a[i + 1]), Number(a[i])); }
      data.set(k, z); return n;
    }
    case "zrem": { const z = live(k); let n = 0; if (z) for (const m of a.slice(1)) n += z.delete(S(m)) ? 1 : 0; return n; }
    case "zrange": {
      const z = live(k); if (!z) return [];
      const m = [...z].sort((x, y) => x[1] - y[1]).map((x) => x[0]);
      let [s, e] = [Number(a[1]), Number(a[2])]; if (e < 0) e = m.length + e;
      return m.slice(s, e + 1);
    }
    case "zremrangebyscore": {
      const z = live(k); let n = 0; if (!z) return 0;
      for (const [m, sc] of [...z]) if (sc >= Number(a[1]) && sc <= Number(a[2])) { z.delete(m); n++; }
      return n;
    }
  }
  throw new Error(`the stand-in has no ${c}`);
}
const redis = http.createServer((req, res) => {
  let body = "";
  req.on("data", (c) => (body += c));
  req.on("end", () => {
    const send = (code, v) => { res.writeHead(code, { "Content-Type": "application/json" }); res.end(JSON.stringify(v)); };
    try {
      const cmd = JSON.parse(body);
      if (req.url.startsWith("/pipeline") || req.url.startsWith("/multi-exec")) send(200, cmd.map((c) => ({ result: command(c) })));
      else send(200, { result: command(cmd) });
    } catch (e) {
      send(400, { error: String(e.message) });
    }
  });
});
await new Promise((ok) => redis.listen(0, "127.0.0.1", ok));
process.env.KV_REST_API_URL = `http://127.0.0.1:${redis.address().port}`;
process.env.KV_REST_API_TOKEN = "local";

// ---- The Blob store, as a folder ----
const help = await import(path.join(site, "lib/help.js"));
const walk = (d) => (fs.existsSync(d) ? fs.readdirSync(d, { withFileTypes: true }).flatMap((e) =>
  e.isDirectory() ? walk(path.join(d, e.name)) : [path.join(d, e.name)]) : []);
help.useFiles({
  async put(p, body) {
    fs.mkdirSync(path.dirname(path.join(dir, p)), { recursive: true });
    fs.writeFileSync(path.join(dir, p), typeof body === "string" ? body : Buffer.from(body));
  },
  async get(p) {
    const f = path.join(dir, p);
    return fs.existsSync(f) ? Readable.toWeb(fs.createReadStream(f)) : null;
  },
  async list(prefix) {
    return walk(dir).map((f) => path.relative(dir, f)).filter((p) => p.startsWith(prefix))
      .map((p) => ({ path: p, size: fs.statSync(path.join(dir, p)).size, at: fs.statSync(path.join(dir, p)).mtime }));
  },
  async del(paths) {
    for (const p of paths) fs.rmSync(path.join(dir, p), { force: true });
  },
});

// ---- The functions ----
const routes = {};
for (const f of fs.readdirSync(path.join(site, "api/help")))
  routes[f.replace(/\.js$/, "")] = await import(path.join(site, "api/help", f));

http.createServer(async (req, res) => {
  const url = new URL(req.url, `http://${req.headers.host}`);
  const m = url.pathname.match(/^\/api\/help\/([a-z]+)$/);
  const handler = m && routes[m[1]] && routes[m[1]][req.method];
  if (!handler) {
    res.writeHead(404);
    return res.end("not found");
  }
  const hasBody = !["GET", "HEAD"].includes(req.method);
  const request = new Request(url, { method: req.method, headers: req.headers, body: hasBody ? Readable.toWeb(req) : undefined, duplex: "half" });
  const response = await handler(request);
  res.writeHead(response.status, Object.fromEntries(response.headers));
  if (response.body) Readable.fromWeb(response.body).pipe(res);
  else res.end();
  console.log(`${req.method} ${url.pathname}${url.search.replace(/secret=[^&]*/, "")} ${response.status}`);
}).listen(Number(port), "0.0.0.0", () => console.log(`help service on :${port}`));
