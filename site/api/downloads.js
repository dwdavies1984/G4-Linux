// GET: how many times G4 Linux's discs have been downloaded, from GitHub's own counts
// (every release's .iso). Cached for an hour at the edge, so GitHub is asked rarely.
// Downloads GitHub no longer counts: a replaced file starts again at 0. The first
// 2026.12.3 CD (Wi-Fi didn't come up) had 2 when the fixed one took its place.
const RETIRED = 2;

export async function GET() {
  let iso = RETIRED, ok = true;
  try {
    for (let page = 1; page <= 5; page++) {
      const r = await fetch(`https://api.github.com/repos/dwdavies1984/G4-Linux/releases?per_page=100&page=${page}`,
        { headers: { Accept: "application/vnd.github+json", "User-Agent": "g4linux.com" } });
      if (!r.ok) { ok = false; break; }
      const releases = await r.json();
      for (const rel of releases)
        for (const a of rel.assets || []) if (a.name.endsWith(".iso")) iso += a.download_count;
      if (releases.length < 100) break;
    }
  } catch { ok = false; }
  return new Response(JSON.stringify(ok ? { iso } : { error: "GitHub didn't answer" }), {
    status: ok ? 200 : 502,
    headers: { "Content-Type": "application/json",
               "Cache-Control": ok ? "public, s-maxage=3600, stale-while-revalidate=86400" : "no-store" },
  });
}
