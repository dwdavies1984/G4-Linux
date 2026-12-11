// What scripts/tests/browser-checks.py checks in G4 Linux's browser. Each check reports to it
// before and after it runs, so one that crashes the page is known by name.
'use strict';

const named = key => new Set((new URLSearchParams(location.search).get(key) || '').split('|').filter(Boolean));
const skip = named('skip'), only = named('only');
const stage = document.getElementById('stage');
const checks = [];
class Skipped extends Error {}

const check = (name, run) => checks.push([name, run]);
const report = what => fetch('/report', { method: 'POST', body: JSON.stringify(what) });
const wait = ms => new Promise(done => setTimeout(done, ms));
const frame = () => new Promise(done => requestAnimationFrame(done));
const painted = () => Promise.race([frame().then(frame).then(() => wait(250)), wait(3000)]);
const must = (ok, why) => { if (!ok) throw new Error(why); };
const same = (got, want) => must(JSON.stringify(got) === JSON.stringify(want), `got ${JSON.stringify(got)}, want ${JSON.stringify(want)}`);
const near = (got, want) => must(want.every((v, i) => Math.abs(got[i] - v) <= 12), `colour ${[...got]}, want ${want}`);
const once = (target, event) => new Promise((done, fail) => {
  target.addEventListener(event, done, { once: true });
  target.addEventListener('error', () => fail(new Error('an error event')), { once: true });
});
const box = style => {
  const el = document.createElement('div');
  el.style.cssText = 'width:200px;height:100px;background:#c83;' + style;
  stage.replaceChildren(el);
  return el;
};
const html = text => { stage.innerHTML = text; return stage.firstElementChild; };
const canvas = (w = 40, h = 40) => {
  const c = document.createElement('canvas');
  c.width = w; c.height = h;
  stage.replaceChildren(c);
  return c.getContext('2d');
};
const ORANGE = [200, 60, 20, 255];

// ---- Styles: draw a box, and check one of its computed values ----
const css = (name, style, property, want) => check(name, async () => {
  const el = box(style);
  if (!property) return;
  const got = getComputedStyle(el)[property];
  must(want instanceof RegExp ? want.test(got) : got === want, `${property} is ${got}, want ${want}`);
});
css('rounded corners', 'border-radius:14px', 'borderTopLeftRadius', '14px');
css('rounded corners in percent', 'border-radius:50%', 'borderTopLeftRadius', '50%');
css('rounded corners with calc', 'border-radius:calc(10% + 4px)', 'borderTopLeftRadius', /10%.*4px|4px.*10%/);
css('gradient stops', 'background:linear-gradient(#c83 20%,#38c 80%)', 'backgroundImage', /20%.*80%/);
css('radial gradient', 'background:radial-gradient(60% 80% at 20% 10%,#c83 10px,#38c)', 'backgroundImage', /radial/);
css('conic gradient', 'background:conic-gradient(from 45deg at 30% 40%,#c83,#38c 50%,#c83)', 'backgroundImage', /conic/);
css('mask', 'mask-image:radial-gradient(50% 50% at 50% 50%,#000 66%,transparent 100%)', 'maskImage', /radial/);
css('clip path', 'clip-path:circle(40% at 50% 50%)', 'clipPath', /circle/);
css('background position and size', 'background:linear-gradient(#c83,#38c) 25% 75%/50% 20px no-repeat', 'backgroundSize', '50% 20px');
css('transform', 'transform:translate(10%,5px) rotate(10deg) scale(1.1)', 'transform', /^matrix/);
css('transform origin', 'transform-origin:25% 75%;transform:rotate(8deg)', 'transformOrigin', '50px 75px');
css('3D transform', 'transform:perspective(400px) rotateY(30deg)', 'transform', /^matrix3d/);
css('calc', 'width:calc(50% - 10px)', 'width', '290px');
css('clamp', 'width:clamp(10px,50%,120px)', 'width', '120px');
css('percentage padding', 'padding-left:5%', 'paddingLeft', '30px');
css('shadows', 'box-shadow:0 18px 50px rgba(0,0,0,.45),inset 0 0 0 4px #38c', 'boxShadow', /50px/);
css('filters', 'filter:blur(6px) saturate(1.4) drop-shadow(4px 4px 3px #000)', 'filter', /blur/);
css('backdrop filter', 'background:#c838;backdrop-filter:blur(8px)');
css('opacity', 'opacity:.5', 'opacity', '0.5');
css('blend mode', 'mix-blend-mode:multiply', 'mixBlendMode', 'multiply');
css('modern colours', 'background:oklch(0.7 0.1 200);outline:3px dashed color-mix(in srgb,red 25%,blue)', 'backgroundColor', /oklch/);
check('animation', async () => {
  const el = box('animation:slide 4s infinite alternate');
  await wait(800);
  must(getComputedStyle(el).transform !== 'none', 'it is not moving');
});
check('transition', async () => {
  const el = box('transition:width .3s');
  el.offsetWidth; el.style.width = '400px';
  await wait(1500);
  same(el.offsetWidth, 400);
});
check('flexbox', async () => {
  const el = box('display:flex;width:300px');
  el.innerHTML = '<i style="flex:1"></i><i style="flex:2"></i>';
  same([...el.children].map(c => c.offsetWidth), [100, 200]);
});
check('grid', async () => {
  const el = box('display:grid;grid-template-columns:1fr 2fr;gap:12px;width:312px');
  el.innerHTML = '<i></i><i></i>';
  same([...el.children].map(c => c.offsetWidth), [100, 200]);
});
check('modern selectors', async () => {
  html('<section class=q><style>.q{container-type:inline-size}.q:has(em){& b{color:rgb(1,2,3)}}@container (min-width:300px){.q em{color:rgb(4,5,6)}}</style><b>b</b><em>e</em></section>');
  same(['b', 'em'].map(t => getComputedStyle(stage.querySelector(t)).color), ['rgb(1, 2, 3)', 'rgb(4, 5, 6)']);
});

// ---- Page features ----
for (const [name, text] of Object.entries({
  'plain text': 'plain <b>bold</b> text, long enough for a vector',
  'curly quotes': 'it’s <b>bold</b> text, long enough for a vector',
  'Cyrillic': 'жирный <b>текст</b> достаточно длинный для вектора',
  'emoji': 'a smile 🙂 <b>bold</b> text, long enough for a vector' }))
  check('markup with ' + name, async () => { html(`<p>${text}</p>`); must(stage.querySelector('b'), 'its tags show as text'); });
check('inline SVG', async () => {
  html('<svg width=200 height=100><defs><linearGradient id=g><stop offset=".2" stop-color="#c83"/><stop offset="1" stop-color="#38c"/></linearGradient></defs><rect width="50%" height="80" rx="12" fill="url(#g)"/><circle cx="150" cy="50" r="30%" fill="#38c" stroke="#000" stroke-dasharray="4 10%"/><text x="10" y="50">Kia ora</text></svg>');
  same(stage.querySelector('rect').getBBox().width, 100);
});
check('web font', async () => {
  document.fonts.add(await new FontFace('Sample', 'url(font.ttf)').load());
  const el = html('<span style="font:40px Sample">Kia ora, iii WWW</span>'), wide = el.offsetWidth;
  el.style.fontFamily = 'monospace';
  must(wide && el.offsetWidth !== wide, 'the font made no difference');
  el.style.fontFamily = 'Sample';
});
check('fonts for the world', async () => {
  const drawn = ch => { const g = canvas(60, 60); g.font = '40px sans-serif'; g.fillText(ch, 5, 45); return g.canvas.toDataURL(); };
  const missing = Object.entries({ Chinese: '漢字', Japanese: 'あい', Korean: '한글', Arabic: 'سم', Hebrew: 'אב', Hindi: 'कख', Thai: 'กข', Greek: 'αβ', Cyrillic: 'жш', 'te reo Māori': 'āē', emoji: '🙂🚀' })
    .filter(([, pair]) => { const [a, b] = [...pair]; return drawn(a) === drawn(b); }).map(([script]) => script);
  must(!missing.length, 'none for ' + missing.join(', '));
});
check('custom elements', async () => {
  customElements.define('g4-el', class extends HTMLElement {
    constructor() { super(); this.attachShadow({ mode: 'open' }).innerHTML = '<b>shadow</b>'; }
  });
  same(html('<g4-el></g4-el>').shadowRoot.textContent, 'shadow');
});
check('dialog', async () => {
  const d = html('<dialog>Kia ora</dialog>');
  d.showModal(); await painted();
  must(d.open && d.matches(':modal'), 'it did not open');
  d.close();
});
check('form controls', async () => {
  const f = html('<form>' + ['text', 'email', 'number', 'date', 'time', 'color', 'range', 'checkbox', 'radio', 'file', 'search', 'password'].map(t => `<input type=${t} name=${t}>`).join('') + '<select name=s><option>a<option selected>b</select><textarea>x</textarea><progress value=.4></progress><button>go</button></form>');
  await painted();
  f.email.value = 'not mail'; must(!f.checkValidity(), 'a bad address passed');
  f.email.value = 'a@b.nz'; must(f.checkValidity(), 'a good address failed');
  f.date.value = '2026-12-11'; same(f.date.valueAsNumber, Date.UTC(2026, 11, 11));
  same(new FormData(f).get('s'), 'b');
});
check('text editing', async () => {
  const el = html('<div contenteditable>Kia </div>');
  getSelection().selectAllChildren(el); getSelection().collapseToEnd(); el.focus();
  document.execCommand('insertText', false, 'ora');
  must(/Kia\s*ora/.test(el.textContent), 'it reads ' + el.textContent);
});
check('observers', async () => {
  const el = box(''), seen = new Set();
  new IntersectionObserver(() => seen.add('in view')).observe(el);
  new ResizeObserver(() => seen.add('size')).observe(el);
  new MutationObserver(() => seen.add('change')).observe(el, { attributes: true });
  el.style.width = '300px';
  await wait(1500);
  same([...seen].sort(), ['change', 'in view', 'size']);
});
check('frames', async () => {
  const f = document.createElement('iframe'), heard = once(window, 'message');
  f.srcdoc = '<script>parent.postMessage("from the frame", "*")<\/script>';
  stage.replaceChildren(f);
  same((await heard).data, 'from the frame');
});
check('history', async () => {
  history.pushState(1, '', '#one');
  const back = once(window, 'popstate');
  history.back(); await back;
  must(location.hash !== '#one', 'it did not go back');
});
check('a big page', async () => {
  const began = performance.now();
  html('<table>' + '<tr><td>Kia ora<td style="padding:2px">G4</tr>'.repeat(1500) + '</table>');
  must(stage.firstElementChild.offsetHeight > 1000, 'no height');
  return `1,500 rows in ${Math.round(performance.now() - began)} ms`;
});

// ---- Images and canvas, with their colours ----
for (const file of ['png', 'jpg', 'gif', 'bmp', 'ico', 'webp', 'lossless.webp', 'avif', 'svg'])
  check('image: ' + file, async () => {
    const src = 'solid.' + file;
    if (!(await fetch(src, { method: 'HEAD' })).ok) throw new Skipped('no sample');
    const img = new Image();
    img.src = src; await img.decode();
    const g = canvas(); g.drawImage(img, 0, 0);
    near(g.getImageData(10, 10, 1, 1).data, ORANGE);
  });
check('canvas colours', async () => {
  const g = canvas();
  g.fillStyle = 'rgb(200,60,20)'; g.fillRect(0, 0, 40, 40);
  near(g.getImageData(5, 5, 1, 1).data, ORANGE);
  const d = g.createImageData(1, 1); d.data.set([10, 120, 240, 255]); g.putImageData(d, 2, 2);
  near(g.getImageData(2, 2, 1, 1).data, [10, 120, 240, 255]);
});
check('canvas saved as a picture', async () => {
  const g = canvas();
  g.fillStyle = 'rgb(200,60,20)'; g.fillRect(0, 0, 40, 40);
  const img = new Image();
  img.src = g.canvas.toDataURL('image/png'); await img.decode();
  const h = canvas(); h.drawImage(img, 0, 0);
  near(h.getImageData(5, 5, 1, 1).data, ORANGE);
});
check('canvas drawing', async () => {
  const g = canvas(200, 100), fill = g.createLinearGradient(0, 0, 200, 0);
  fill.addColorStop(.2, '#c83'); fill.addColorStop(1, '#38c');
  g.fillStyle = fill; g.shadowBlur = 8; g.shadowColor = '#000'; g.rotate(.1);
  g.beginPath(); g.roundRect(20, 10, 120, 60, 12); g.fill(); g.arc(150, 50, 30, 0, 6); g.stroke();
  g.font = '20px sans-serif'; g.fillText('Kia ora', 30, 60);
});

// ---- JavaScript ----
check('numbers', async () => same([0.1 + 0.2, (1234567.891).toFixed(2), parseInt('ff', 16), -7 >>> 28, Math.hypot(3, 4), 2 ** 53, 5e-324], [0.30000000000000004, '1234567.89', 255, 15, 5, 9007199254740992, 5e-324]));
check('big integers', async () => same((2n ** 100n).toString(), '1267650600228229401496703205376'));
check('byte order', async () => {
  const v = new DataView(new ArrayBuffer(8));
  v.setInt32(0, 0x01020304); same(v.getUint8(0), 1);
  v.setInt32(0, 0x01020304, true); same(v.getUint8(0), 4);
  v.setFloat64(0, Math.PI, true); same(v.getFloat64(0, true), Math.PI);
  same([...new Float32Array([1, -2.5]), ...new Int16Array([-300]), ...new Float64Array([1e300])], [1, -2.5, -300, 1e300]);
});
check('JSON', async () => { const o = { a: [1, 2.5, null, true], 'ключ': 'it’s “so” 🙂\n' }; same(JSON.parse(JSON.stringify(o)), o); });
check('regular expressions', async () => same(['Kia ora Māori'.replace(/\p{L}+/gu, w => w.length), '$42'.match(/(?<=\$)(?<n>\d+)/).groups.n], ['3 3 5', '42']));
check('dates and money', async () => same([new Date(Date.UTC(2026, 11, 11)).toLocaleDateString('en-NZ', { timeZone: 'Pacific/Auckland', day: 'numeric', month: 'long', year: 'numeric' }), new Intl.NumberFormat('en-NZ', { style: 'currency', currency: 'NZD' }).format(1234.5)], ['11 December 2026', '$1,234.50']));
check('async code', async () => { const got = []; for await (const x of (async function* () { yield 1; await wait(5); yield 2; })()) got.push(x); same([...got, ...await Promise.all([3, wait(5).then(() => 4)])], [1, 2, 3, 4]); });
check('text encoding', async () => same([new TextDecoder('utf-16le').decode(new Uint8Array([0x34, 0, 0x31, 0])), new TextDecoder('utf-16be').decode(new Uint8Array([0, 0x34, 0, 0x31])), [...new TextEncoder().encode('ā')], atob(btoa('Kia ora'))], ['41', '41', [196, 129], 'Kia ora']));
check('hex', async () => { if (!Uint8Array.fromHex) throw new Skipped('not in this WebKit'); same(Uint8Array.fromHex('0123456789abcdef'.repeat(2)).toHex(), '0123456789abcdef'.repeat(2)); same(Uint8Array.fromHex('0123456789abcdef'.repeat(2))[0], 1); });
check('hashing', async () => same([...new Uint8Array(await crypto.subtle.digest('SHA-256', new TextEncoder().encode('abc')))].map(b => b.toString(16).padStart(2, '0')).join(''), 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'));
check('encryption', async () => {
  const key = await crypto.subtle.generateKey({ name: 'AES-GCM', length: 256 }, true, ['encrypt', 'decrypt']), iv = crypto.getRandomValues(new Uint8Array(12));
  const secret = await crypto.subtle.encrypt({ name: 'AES-GCM', iv }, key, new TextEncoder().encode('Kia ora'));
  same(new TextDecoder().decode(await crypto.subtle.decrypt({ name: 'AES-GCM', iv }, key, secret)), 'Kia ora');
});
check('workers', async () => {
  const w = new Worker(URL.createObjectURL(new Blob(['onmessage = e => postMessage(e.data.map(x => x * 2))'])));
  w.postMessage(new Float32Array([1, 2.5, -3]));
  same([...(await once(w, 'message')).data], [2, 5, -6]);
});
check('WebAssembly', async () => {
  if (typeof WebAssembly !== 'object') throw new Skipped('not in this WebKit');
  const bytes = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 7, 1, 96, 2, 127, 127, 1, 127, 3, 2, 1, 0, 7, 7, 1, 3, 97, 100, 100, 0, 0, 10, 9, 1, 7, 0, 32, 0, 32, 1, 106, 11]);
  same((await WebAssembly.instantiate(bytes)).instance.exports.add(2, 3), 5);
});
check('speed', async () => { const began = performance.now(); let n = 0; for (let i = 0; i < 1e6; i++) n = (n + i * 7) % 1013; return `a million loops in ${Math.round(performance.now() - began)} ms`; });

// ---- Storage ----
check('local storage', async () => { localStorage.g4 = 'it’s kept'; same(localStorage.g4, 'it’s kept'); });
check('cookies', async () => {
  document.cookie = 'page=yes; path=/';
  await fetch('/cookie');
  const sent = await (await fetch('/cookie')).text();
  must(/page=yes/.test(sent) && /served=yes/.test(sent), 'sent: ' + sent);
});
check('IndexedDB', async () => {
  const ask = r => new Promise((done, fail) => { r.onsuccess = () => done(r.result); r.onerror = () => fail(r.error); });
  await ask(indexedDB.deleteDatabase('g4'));
  const open = indexedDB.open('g4', 1);
  open.onupgradeneeded = () => open.result.createObjectStore('s');
  const db = await ask(open), store = () => db.transaction('s', 'readwrite').objectStore('s');
  for (const key of ['b', 10, -2.5, 'ā', new Date(0), 3]) await ask(store().put({ key }, key));
  same(await ask(store().getAllKeys()), [-2.5, 3, 10, new Date(0), 'b', 'ā']);
  same(await ask(store().get(10)), { key: 10 });
  db.close();
});
check('cache storage', async () => { const c = await caches.open('g4'); await c.put('/hello.txt', new Response('kept')); same(await (await c.match('/hello.txt')).text(), 'kept'); });

// ---- Networking ----
check('fetch', async () => same([await (await fetch('/hello.txt')).text(), (await fetch('/redirect')).redirected, await (await fetch('/gzip')).text(), await (await fetch('/echo', { method: 'POST', body: '{"a":1}' })).json()], ['Kia ora', true, 'Kia ora, zipped', { a: 1 }]));
check('XMLHttpRequest', async () => { const x = new XMLHttpRequest(); x.open('GET', '/hello.txt'); x.send(); await once(x, 'load'); same(x.responseText, 'Kia ora'); });
check('WebSocket', async () => {
  const ws = new WebSocket(`ws://${location.host}/ws`);
  ws.binaryType = 'arraybuffer';
  await once(ws, 'open');
  ws.send('Kia ora ā'); same((await once(ws, 'message')).data, 'Kia ora ā');
  ws.send(new Uint8Array([1, 2, 250])); same([...new Uint8Array((await once(ws, 'message')).data)], [1, 2, 250]);
  ws.close();
});
check('server events', async () => { const es = new EventSource('/events'); same((await once(es, 'message')).data, 'one'); es.close(); });
check('files and streams', async () => {
  const zipped = new Blob(['Kia ora '.repeat(200)]).stream().pipeThrough(new CompressionStream('gzip'));
  same((await new Response(zipped.pipeThrough(new DecompressionStream('gzip'))).text()).length, 1600);
});

// ---- Sound and video ----
// Not AV1: it is too much for a G4, and a site that hears so offers H.264 or VP9 instead.
check('sound and video types', async () => {
  const v = document.createElement('video'), no = Object.entries({ MP3: 'audio/mpeg', AAC: 'audio/mp4; codecs="mp4a.40.2"', Opus: 'audio/ogg; codecs="opus"', Vorbis: 'audio/ogg; codecs="vorbis"', FLAC: 'audio/flac', 'H.264': 'video/mp4; codecs="avc1.42E01E"', VP9: 'video/webm; codecs="vp9"' })
    .filter(([, type]) => !v.canPlayType(type)).map(([name]) => name);
  must(!no.length, 'cannot play ' + no.join(', '));
});
check('a sound file', async () => { const a = new Audio('sample.wav'); await once(a, 'loadedmetadata'); must(a.duration > .5, 'no length'); return `${a.duration.toFixed(1)} s`; });
for (const file of ['sample.mp4', 'sample.webm', 'sample.mp3', 'sample.ogg'])
  check('plays ' + file, async () => {
    if (!(await fetch(file, { method: 'HEAD' })).ok) throw new Skipped('no sample');
    const film = /mp4|webm/.test(file), m = document.createElement(film ? 'video' : 'audio');
    m.preload = 'auto'; m.muted = true; m.src = file;
    stage.replaceChildren(m);
    await once(m, film ? 'loadeddata' : 'loadedmetadata');
    must(m.duration > 1, `its length is ${m.duration}`);
    if (!film) return;
    const g = canvas();
    g.drawImage(m, 0, 0, 40, 40);
    near(g.getImageData(10, 10, 1, 1).data, ORANGE);
  });
check('WebGL', async () => { if (!document.createElement('canvas').getContext('webgl')) throw new Skipped('off'); });

(async () => {
  let right = 0, wrong = 0;
  for (const [name, run] of checks) {
    if (skip.has(name) || (only.size && !only.has(name))) continue;
    document.getElementById('now').textContent = name;
    await report({ name, state: 'start' });
    let state = 'right', detail = '';
    try {
      detail = await Promise.race([run(), wait(60000).then(() => { throw new Error('no answer in a minute'); })]) || '';
      await painted();
    } catch (e) { state = e instanceof Skipped ? 'skipped' : 'wrong'; detail = String(e && e.message || e); }
    if (state === 'right') right++; else if (state === 'wrong') wrong++;
    const li = document.createElement('li');
    li.className = state; li.textContent = name + (state === 'right' ? '' : ': ' + state);
    document.getElementById('rows').append(li);
    await report({ name, state, detail });
  }
  stage.replaceChildren();
  document.title = `G4 browser checks: ${wrong ? `${wrong} wrong` : 'all right'}`;
  document.getElementById('now').textContent = `${right} right, ${wrong} wrong`;
  await report({ name: '', state: 'finished' });
})();
