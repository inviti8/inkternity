// Inkternity web reader SPIKE. Throwaway: plain WebGL2, no dependencies.
// Draws the folder written by `inkternity --web-export-spike` with free
// pan/zoom/rotate and waypoint navigation, and reports the numbers we need
// (frame time, draw calls, GPU texture memory, load queue).
//
// Camera model is the app's: screenPx -> W = R(r) * px * s + (x, y), all doubles.
'use strict';

const canvas = document.getElementById('c');
const hud = document.getElementById('hud');
const gl = canvas.getContext('webgl2', { antialias: true, alpha: false, premultipliedAlpha: true });
if (!gl) { hud.textContent = 'WebGL2 not available'; throw new Error('no webgl2'); }

const BASE = new URLSearchParams(location.search).get('scene') || '.';
const IS_MOBILE = /Android|iPhone|iPad|iPod/i.test(navigator.userAgent);
const MAX_TILES = IS_MOBILE ? 200 : 900;          // 512px RGBA tile ~= 1 MB on the GPU
const MAX_PARALLEL = 6;
const MIN_SHIFT_BEFORE_DISAPPEAR = 11;            // app: cull below 2^-11 of camera scale

// ---------- shaders ----------
function program(vs, fs) {
  const p = gl.createProgram();
  for (const [type, src] of [[gl.VERTEX_SHADER, vs], [gl.FRAGMENT_SHADER, fs]]) {
    const s = gl.createShader(type);
    gl.shaderSource(s, src); gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s));
    gl.attachShader(p, s);
  }
  gl.linkProgram(p);
  if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(p));
  const u = {};
  const n = gl.getProgramParameter(p, gl.ACTIVE_UNIFORMS);
  for (let i = 0; i < n; i++) { const name = gl.getActiveUniform(p, i).name; u[name] = gl.getUniformLocation(p, name); }
  return { p, u };
}
const XF = `
uniform vec4 u_m;      // 2x2 local->screen px (column major: a.x a.y b.x b.y)
uniform vec2 u_t;      // translation, screen px
uniform vec2 u_win;    // window size, logical px
vec4 place(vec2 l) {
  vec2 p = vec2(u_m.x * l.x + u_m.z * l.y, u_m.y * l.x + u_m.w * l.y) + u_t;
  return vec4(p.x / u_win.x * 2.0 - 1.0, 1.0 - p.y / u_win.y * 2.0, 0.0, 1.0);
}`;
const meshProg = program(`#version 300 es
in vec2 a_pos;${XF}
void main() { gl_Position = place(a_pos); }`, `#version 300 es
precision mediump float; uniform vec4 u_color; out vec4 o;
void main() { o = u_color; }`);
const texProg = program(`#version 300 es
in vec2 a_pos; uniform vec4 u_rect; uniform vec4 u_uv; out vec2 v_uv;${XF}
void main() {
  v_uv = mix(u_uv.xy, u_uv.zw, a_pos);
  gl_Position = place(u_rect.xy + a_pos * u_rect.zw);
}`, `#version 300 es
precision mediump float; uniform sampler2D u_tex; uniform float u_alpha; in vec2 v_uv; out vec4 o;
void main() { o = texture(u_tex, v_uv) * u_alpha; }`);

const quadVbo = gl.createBuffer();
gl.bindBuffer(gl.ARRAY_BUFFER, quadVbo);
gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([0, 0, 1, 0, 0, 1, 1, 1]), gl.STATIC_DRAW);

// ---------- state ----------
let scene = null;
const cam = { x: 0, y: 0, s: 1, r: 0 };
let winW = 1, winH = 1, dpr = 1;
const stats = { draws: 0, tris: 0, tilesDrawn: 0, culled: 0, fallback: 0, waiting: 0 };
let frameNo = 0;

// ---------- texture cache (LRU) ----------
const tex = new Map();          // file -> {state, tex, used, bytes}
let loading = 0;
const queue = [];               // newest request last; popped first
let gpuBytes = 0;

function requestTex(file, pinned) {
  let e = tex.get(file);
  if (!e) {
    e = { state: 'queued', tex: null, used: frameNo, bytes: 0, pinned: !!pinned, file };
    tex.set(file, e); queue.push(e);
  }
  // On-screen requests outrank prefetch requests made in the same frame.
  e.used = Math.max(e.used, requestOnly ? frameNo : frameNo + 0.5);
  return e.state === 'ready' ? e : null;
}
function pump() {
  while (loading < MAX_PARALLEL && queue.length) {
    // Most recently wanted first: what is on screen now beats the background backlog.
    let bi = 0;
    for (let i = 1; i < queue.length; i++) if (queue[i].used > queue[bi].used) bi = i;
    const e = queue.splice(bi, 1)[0];
    if (e.state !== 'queued') continue;
    if (!e.pinned && frameNo - e.used > 30) { tex.delete(e.file); continue; }   // scrolled away before load
    e.state = 'loading'; loading++;
    fetch(BASE + '/' + e.file).then(r => r.blob())
      .then(b => createImageBitmap(b, { premultiplyAlpha: 'premultiply', colorSpaceConversion: 'none' }))
      .then(bmp => {
        const t = gl.createTexture();
        gl.bindTexture(gl.TEXTURE_2D, t);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, bmp);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
        e.tex = t; e.bytes = bmp.width * bmp.height * 4; e.w = bmp.width; e.h = bmp.height;
        gpuBytes += e.bytes; e.state = 'ready'; bmp.close();
      })
      .catch(() => { e.state = 'failed'; })
      .finally(() => { loading--; });
  }
}
let readyCount = 0;
function evict() {
  let n = 0;
  for (const e of tex.values()) if (e.state === 'ready' && !e.pinned) n++;
  readyCount = n;
  if (n <= MAX_TILES) return;
  const list = [...tex.values()].filter(e => e.state === 'ready' && !e.pinned).sort((a, b) => a.used - b.used);
  for (let i = 0; i < list.length && n > MAX_TILES; i++) {
    const e = list[i];
    if (e.used >= frameNo - 1) break;
    gl.deleteTexture(e.tex); gpuBytes -= e.bytes; tex.delete(e.file); n--;
  }
}

// ---------- scene prep ----------
const items = [];        // flattened, in draw order (bottom first)
const flipbooks = [];
let meshBytes = 0, meshTrisLoaded = 0;

function localBounds(c) {
  if (c.t === 'raster') return [c.ox, c.oy, c.ox + c.w, c.oy + c.h];
  if (c.t === 'mesh') return c.bb;
  if (c.t === 'image') return [Math.min(c.p1[0], c.p2[0]), Math.min(c.p1[1], c.p2[1]), Math.max(c.p1[0], c.p2[0]), Math.max(c.p1[1], c.p2[1])];
  return null;
}
function toW(xf, lx, ly) {
  const cs = Math.cos(xf.r), sn = Math.sin(xf.r);
  return [xf.x + (cs * lx - sn * ly) * xf.s, xf.y + (sn * lx + cs * ly) * xf.s];
}
function prep(node, ctx) {
  if (!node.visible || node.kind === 1) return;            // hidden, or SKETCH kind
  ctx = Object.assign({}, ctx, { alpha: ctx.alpha * node.alpha });
  if (node.parallaxGroup) ctx.parallax = node.parallaxGroup;
  if (node.children) {
    let fb = null;
    if (node.flipbook && node.flipbook.fps > 0 && node.children.length > 1) {
      fb = { cfg: node.flipbook, n: node.children.length, frame: 0, t: 0, playing: false, onScreen: false,
             bb: [Infinity, Infinity, -Infinity, -Infinity], name: node.name };
      flipbooks.push(fb);
    }
    // index 0 draws on top -> walk the list backwards for bottom-first order
    for (let i = node.children.length - 1; i >= 0; i--)
      prep(node.children[i], fb ? Object.assign({}, ctx, { fb, fbIndex: i }) : ctx);
    return;
  }
  const depth = node.parallaxDepth || 0;
  for (const c of node.components) {
    if (c.t === 'skipped') continue;
    const lb = localBounds(c);
    if (!lb) continue;
    const it = { c, lb, alpha: ctx.alpha, fb: ctx.fb || null, fbIndex: ctx.fbIndex || 0,
                 parallax: depth !== 0 && ctx.parallax ? { g: ctx.parallax, depth } : null };
    if (it.fb) {
      for (const [lx, ly] of [[lb[0], lb[1]], [lb[2], lb[1]], [lb[0], lb[3]], [lb[2], lb[3]]]) {
        const [wx, wy] = toW(c.xf, lx, ly);
        it.fb.bb[0] = Math.min(it.fb.bb[0], wx); it.fb.bb[1] = Math.min(it.fb.bb[1], wy);
        it.fb.bb[2] = Math.max(it.fb.bb[2], wx); it.fb.bb[3] = Math.max(it.fb.bb[3], wy);
      }
    }
    if (c.t === 'raster') {
      // The coarsest level is small; keep it resident as the fallback while finer tiles load.
      const top = c.levels[c.levels.length - 1];
      for (const t of top.tiles) requestTex('tiles/' + t.f, true);
    }
    items.push(it);
  }
}

// ---------- transforms ----------
// Returns {m:[a,b,c,d], t:[x,y], k} mapping component-local -> logical screen px for camera `cm`.
function xform(xf, cm) {
  const k = xf.s / cm.s, r = xf.r - cm.r;
  const cs = Math.cos(r) * k, sn = Math.sin(r) * k;
  const dx = (xf.x - cm.x) / cm.s, dy = (xf.y - cm.y) / cm.s;     // doubles: subtract first, then scale
  const cc = Math.cos(-cm.r), ss = Math.sin(-cm.r);
  return { m: [cs, sn, -sn, cs], t: [cc * dx - ss * dy, ss * dx + cc * dy], k };
}
function screenBounds(X, lb) {
  let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
  for (const [lx, ly] of [[lb[0], lb[1]], [lb[2], lb[1]], [lb[0], lb[3]], [lb[2], lb[3]]]) {
    const x = X.m[0] * lx + X.m[2] * ly + X.t[0], y = X.m[1] * lx + X.m[3] * ly + X.t[1];
    if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
  }
  return [x0, y0, x1, y1];
}
function parallaxCam(p) {
  // derived.pos = anchor + (cam.pos - anchor) * (1 - r*(1 - 1/(1+d))), r = min(1, camScale/refScale)
  let r = cam.s / p.g.refScale; if (!(r < 1)) r = 1; if (r < 0) r = 0;
  const keep = 1 - r * (1 - 1 / (1 + p.depth));
  return { x: p.g.ax + (cam.x - p.g.ax) * keep, y: p.g.ay + (cam.y - p.g.ay) * keep, s: cam.s, r: cam.r };
}

// ---------- drawing ----------
let curProg = null;
function use(pr, X) {
  if (curProg !== pr) {
    curProg = pr; gl.useProgram(pr.p);
    gl.uniform2f(pr.u.u_win, winW, winH);
  }
  gl.uniform4f(pr.u.u_m, X.m[0], X.m[1], X.m[2], X.m[3]);
  gl.uniform2f(pr.u.u_t, X.t[0], X.t[1]);
}
function bindQuad() {
  gl.bindBuffer(gl.ARRAY_BUFFER, quadVbo);
  gl.enableVertexAttribArray(0);
  gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
}
// When set, a pass only requests textures/meshes (prefetch) and draws nothing.
let requestOnly = false;
function drawTile(e, rect, uv, alpha) {
  if (requestOnly) return;
  gl.bindTexture(gl.TEXTURE_2D, e.tex);
  gl.uniform4f(texProg.u.u_rect, rect[0], rect[1], rect[2], rect[3]);
  gl.uniform4f(texProg.u.u_uv, uv[0], uv[1], uv[2], uv[3]);
  gl.uniform1f(texProg.u.u_alpha, alpha);
  gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
  stats.draws++; stats.tilesDrawn++;
}
// Draw raster level L; any tile not yet loaded is covered by the next coarser level first.
function drawRasterLevel(it, X, L, sb) {
  const c = it.c, lv = c.levels[L];
  const fx = c.w / lv.w, fy = c.h / lv.h;       // level px -> local units
  const vis = [];
  let missing = false;
  for (const t of lv.tiles) {
    const lb = [c.ox + t.x * fx, c.oy + t.y * fy, c.ox + (t.x + t.w) * fx, c.oy + (t.y + t.h) * fy];
    const b = screenBounds(X, lb);
    if (b[2] < 0 || b[3] < 0 || b[0] > winW || b[1] > winH) continue;
    const e = requestTex('tiles/' + t.f, L === c.levels.length - 1);
    if (!e) { missing = true; if (!requestOnly) stats.waiting++; }
    vis.push([e, lb]);
  }
  if (missing && L + 1 < c.levels.length) { if (!requestOnly) stats.fallback++; drawRasterLevel(it, X, L + 1, sb); }
  for (const [e, lb] of vis)
    if (e) drawTile(e, [lb[0], lb[1], lb[2] - lb[0], lb[3] - lb[1]], [0, 0, 1, 1], it.alpha);
}
function loadMesh(c) {
  c.mesh = { state: 'loading' };
  fetch(BASE + '/mesh/' + c.f).then(r => r.arrayBuffer()).then(buf => {
    const vbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
    gl.bufferData(gl.ARRAY_BUFFER, buf, gl.STATIC_DRAW);
    c.mesh = { state: 'ready', vbo };
    meshBytes += buf.byteLength; meshTrisLoaded += buf.byteLength / 24;
  }).catch(() => { c.mesh = { state: 'failed' }; });
}

function drawItem(it) {
  if (it.fb && it.fb.frame !== it.fbIndex && !requestOnly) {
    // Hidden flip-book frame: fetch its tiles now so it is sharp the first time it shows.
    if (!it.fb.onScreen) return;
    requestOnly = true; drawItem(it); requestOnly = false;
    return;
  }
  const cm = it.parallax ? parallaxCam(it.parallax) : cam;
  const X = xform(it.c.xf, cm);
  if (X.k < 1 / (1 << MIN_SHIFT_BEFORE_DISAPPEAR)) { stats.culled++; return; }
  const sb = screenBounds(X, it.lb);
  if (sb[2] < 0 || sb[3] < 0 || sb[0] > winW || sb[1] > winH) { stats.culled++; return; }
  if (Math.max(sb[2] - sb[0], sb[3] - sb[1]) < 0.5) { stats.culled++; return; }
  const c = it.c;
  if (c.t === 'raster') {
    use(texProg, X); bindQuad();
    const pxScale = X.k * dpr;                       // device px per level-0 px
    let L = Math.floor(Math.log2(1 / Math.max(pxScale, 1e-9)) + 0.5);   // tiles shown at 0.71x..1.41x
    L = Math.max(0, Math.min(c.levels.length - 1, L));
    drawRasterLevel(it, X, L, sb);
  } else if (c.t === 'mesh') {
    if (!c.mesh) loadMesh(c);
    if (c.mesh.state !== 'ready') { if (!requestOnly) stats.waiting++; return; }
    if (requestOnly) return;
    use(meshProg, X);
    gl.bindBuffer(gl.ARRAY_BUFFER, c.mesh.vbo);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    for (const b of c.batches) {
      const a = b.rgba[3] * it.alpha;
      gl.uniform4f(meshProg.u.u_color, b.rgba[0] * a, b.rgba[1] * a, b.rgba[2] * a, a);
      gl.drawArrays(gl.TRIANGLES, b.first, b.count);
      stats.draws++; stats.tris += b.count / 3;
    }
  } else if (c.t === 'image') {
    const e = requestTex('img/' + c.f, true);
    if (!e) { if (!requestOnly) stats.waiting++; return; }
    use(texProg, X); bindQuad();
    const w = c.p2[0] - c.p1[0], h = c.p2[1] - c.p1[1];
    drawTile(e, [c.p1[0] + c.c1[0] * w, c.p1[1] + c.c1[1] * h, (c.c2[0] - c.c1[0]) * w, (c.c2[1] - c.c1[1]) * h],
             [c.c1[0], c.c1[1], c.c2[0], c.c2[1]], it.alpha);
  }
}

function tickFlipbooks(dt) {
  for (const fb of flipbooks) {
    // AUTO trigger: (re)start on the rising edge of "on screen and big enough".
    const X = xform({ x: 0, y: 0, s: 1, r: 0 }, cam);
    const b = screenBounds(X, fb.bb);
    const visible = !(b[2] < 0 || b[3] < 0 || b[0] > winW || b[1] > winH);
    const px = visible ? Math.max(b[2] - b[0], b[3] - b[1]) : 0;
    const minPx = fb.cfg.minPx;
    const on = minPx <= 0 ? px > 0 : px >= (fb.onScreen ? minPx * 0.8 : minPx);
    if (on && !fb.onScreen) { fb.t = 0; fb.playing = true; }
    fb.onScreen = on;
    if (!on || !fb.playing) continue;
    fb.t += dt;
    const step = Math.floor(fb.t * fb.cfg.fps), n = fb.n;
    let i;
    if (fb.cfg.style === 0) i = Math.min(step, n - 1);                       // ONCE
    else if (fb.cfg.style === 2) { const m = step % (2 * n - 2); i = m < n ? m : 2 * n - 2 - m; }   // PING_PONG
    else i = step % n;                                                       // LOOP
    fb.frame = fb.cfg.invert ? n - 1 - i : i;
  }
}

// ---------- waypoint navigation (port of DrawCamera::smooth_move_to / update_main) ----------
const EASING = [[0, 0, 1, 1], [0.25, 0.1, 0.25, 1], [0.42, 0, 1, 1], [0, 0, 0.58, 1], [0.42, 0, 0.58, 1]];
function bezier(e, x) {
  const [x1, y1, x2, y2] = e;
  const f = (t, a, b) => 3 * a * t * (1 - t) * (1 - t) + 3 * b * t * t * (1 - t) + t * t * t;
  let t = x;
  for (let i = 0; i < 8; i++) {
    const d = 3 * x1 * (1 - t) * (1 - 3 * t) + 3 * x2 * t * (2 - 3 * t) + 3 * t * t;
    if (Math.abs(d) < 1e-6) break;
    t -= (f(t, x1, x2) - x) / d; t = Math.min(1, Math.max(0, t));
  }
  return f(t, y1, y2);
}
function camCenter(cm) {
  const cs = Math.cos(cm.r), sn = Math.sin(cm.r), hx = winW / 2 * cm.s, hy = winH / 2 * cm.s;
  return [cm.x + cs * hx - sn * hy, cm.y + sn * hx + cs * hy];
}
function setCamAbout(cx, cy, s, r) {
  const cs = Math.cos(r), sn = Math.sin(r), hx = winW / 2 * s, hy = winH / 2 * s;
  cam.s = s; cam.r = r; cam.x = cx - (cs * hx - sn * hy); cam.y = cy - (sn * hx + cs * hy);
}
function waypointTarget(n) {
  const cs = Math.cos(n.cam.r), sn = Math.sin(n.cam.r);
  const hx = n.window[0] / 2 * n.cam.s, hy = n.window[1] / 2 * n.cam.s;
  // Fit the artist's framing inside this window (see note in the spike report:
  // the app's own aspect rule needs checking before this is called faithful).
  const fit = Math.max(n.window[0] / winW, n.window[1] / winH);
  return { cx: n.cam.x + cs * hx - sn * hy, cy: n.cam.y + sn * hx + cs * hy, s: n.cam.s * fit, r: n.cam.r };
}
let move = null, current = 0, pauseLeft = 0;
// Authored-frame mask: while the reader is following waypoints, black out
// everything outside the framing the artist saved. Free pan/zoom drops it.
let guided = true, maskOn = true, aspect = 1;
const maskEl = document.getElementById('mask');
let coverEl = document.getElementById('cover'), quietFrames = 0, startTime = performance.now();
function wpAspect(i) { const n = scene.waypoints[i]; return n.window[0] / n.window[1]; }
function updateMask() {
  const w = Math.min(winW, winH * aspect), h = w / aspect;
  maskEl.style.left = (winW - w) / 2 + 'px'; maskEl.style.top = (winH - h) / 2 + 'px';
  maskEl.style.width = w + 'px'; maskEl.style.height = h + 'px';
  maskEl.style.opacity = guided && maskOn ? 1 : 0;
}
const history = [];
function goTo(index, instant) {
  const n = scene.waypoints[index], T = waypointTarget(n);
  const [sx, sy] = camCenter(cam);
  current = index; pauseLeft = 0; guided = true;
  move = { s0: cam.s, r0: cam.r, sx, sy, T, t: 0, a0: instant ? wpAspect(index) : aspect, a1: wpAspect(index),
           dur: instant ? 0 : scene.jumpTransitionTime / Math.max(0.01, n.speed), easing: EASING[n.easing] || EASING[1] };
}
function firstEdgeFrom(i) { const e = scene.edges.find(e => e.from === i); return e ? e.to : -1; }
function next() { const t = firstEdgeFrom(current); if (t < 0) return; if (!scene.waypoints[current].transition) history.push(current); goTo(t); }
function back() { if (history.length) goTo(history.pop()); }
function tickMove(dt) {
  if (!move) {
    if (pauseLeft > 0) { pauseLeft -= dt; if (pauseLeft <= 0) { const t = firstEdgeFrom(current); if (t >= 0) goTo(t); } }
    return;
  }
  move.t += dt;
  const lin = move.dur <= 0.01 ? 1 : Math.min(1, move.t / move.dur), t = bezier(move.easing, lin);
  const { s0, T } = move, mx = move.sx - T.cx, my = move.sy - T.cy;
  let s, cx, cy;
  if (Math.abs(Math.log2(s0) - Math.log2(T.s)) < 3) {
    s = s0 + (T.s - s0) * t; cx = T.cx + mx * (1 - t); cy = T.cy + my * (1 - t);
  } else {
    s = Math.pow(2, Math.log2(s0) + (Math.log2(T.s) - Math.log2(s0)) * t);
    s = Math.min(Math.max(s, Math.min(s0, T.s)), Math.max(s0, T.s));
    const f = 1 - (s - s0) / (T.s - s0); cx = T.cx + mx * f; cy = T.cy + my * f;
  }
  let dr = (T.r - move.r0) % (2 * Math.PI);
  if (dr > Math.PI) dr -= 2 * Math.PI; if (dr < -Math.PI) dr += 2 * Math.PI;
  setCamAbout(cx, cy, s, move.r0 + dr * t);
  aspect = move.a0 + (move.a1 - move.a0) * t;
  if (lin >= 1) {
    setCamAbout(T.cx, T.cy, T.s, T.r); aspect = move.a1; move = null;
    const n = scene.waypoints[current];
    if (n.transition && firstEdgeFrom(current) >= 0) pauseLeft = Math.max(n.stopTime, 0.0001);
  }
}

// ---------- input ----------
const pointers = new Map();
let gesture = null;
function screenToW(px, py, cm = cam) {
  const cs = Math.cos(cm.r), sn = Math.sin(cm.r);
  return [cm.x + (cs * px - sn * py) * cm.s, cm.y + (sn * px + cs * py) * cm.s];
}
function zoomAbout(px, py, factor, dRot = 0) {
  const [wx, wy] = screenToW(px, py);
  cam.s *= factor; cam.r += dRot;
  const cs = Math.cos(cam.r), sn = Math.sin(cam.r);
  cam.x = wx - (cs * px - sn * py) * cam.s; cam.y = wy - (sn * px + cs * py) * cam.s;
}
canvas.addEventListener('wheel', e => { e.preventDefault(); if (move) return; guided = false; zoomAbout(e.clientX, e.clientY, Math.exp(e.deltaY * 0.0015)); }, { passive: false });
canvas.addEventListener('pointerdown', e => { canvas.setPointerCapture(e.pointerId); pointers.set(e.pointerId, [e.clientX, e.clientY]); gesture = null; });
canvas.addEventListener('pointerup', e => { pointers.delete(e.pointerId); gesture = null; });
canvas.addEventListener('pointercancel', e => { pointers.delete(e.pointerId); gesture = null; });
canvas.addEventListener('pointermove', e => {
  if (!pointers.has(e.pointerId) || move) return;
  const prev = pointers.get(e.pointerId);
  pointers.set(e.pointerId, [e.clientX, e.clientY]);
  guided = false;
  if (pointers.size === 1) {
    const dx = e.clientX - prev[0], dy = e.clientY - prev[1];
    const cs = Math.cos(cam.r), sn = Math.sin(cam.r);
    cam.x -= (cs * dx - sn * dy) * cam.s; cam.y -= (sn * dx + cs * dy) * cam.s;
  } else if (pointers.size === 2) {
    const [a, b] = [...pointers.values()];
    const g = { cx: (a[0] + b[0]) / 2, cy: (a[1] + b[1]) / 2, d: Math.hypot(b[0] - a[0], b[1] - a[1]), ang: Math.atan2(b[1] - a[1], b[0] - a[0]) };
    if (gesture) {
      const dx = g.cx - gesture.cx, dy = g.cy - gesture.cy;
      const cs = Math.cos(cam.r), sn = Math.sin(cam.r);
      cam.x -= (cs * dx - sn * dy) * cam.s; cam.y -= (sn * dx + cs * dy) * cam.s;
      zoomAbout(g.cx, g.cy, gesture.d / Math.max(g.d, 1), -(g.ang - gesture.ang));
    }
    gesture = g;
  }
});
addEventListener('keydown', e => { if (e.key === 'ArrowRight') next(); else if (e.key === 'ArrowLeft') back(); else if (e.key === 'f') maskOn = !maskOn; });
document.getElementById('frame').onclick = () => { maskOn = !maskOn; };
document.getElementById('next').onclick = next;
document.getElementById('back').onclick = back;

// ---------- frame loop ----------
function resize() {
  dpr = Math.min(window.devicePixelRatio || 1, 2);
  winW = canvas.clientWidth; winH = canvas.clientHeight;
  const w = Math.round(winW * dpr), h = Math.round(winH * dpr);
  if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
}
let last = performance.now(), acc = 0, accN = 0, worst = 0, hudText = '';
function frame(now) {
  const dt = Math.min(0.1, (now - last) / 1000); last = now;
  frameNo++;
  resize();
  tickMove(dt); tickFlipbooks(dt);
  stats.draws = stats.tris = stats.tilesDrawn = stats.culled = stats.fallback = stats.waiting = 0;
  curProg = null;
  gl.viewport(0, 0, canvas.width, canvas.height);
  const bg = scene.background;
  gl.clearColor(bg[0], bg[1], bg[2], 1); gl.clear(gl.COLOR_BUFFER_BIT);
  gl.enable(gl.BLEND); gl.blendFunc(gl.ONE, gl.ONE_MINUS_SRC_ALPHA);     // premultiplied
  gl.activeTexture(gl.TEXTURE0);
  const t0 = performance.now();
  for (const it of items) drawItem(it);
  const cpu = performance.now() - t0;
  if (frameNo % 8 === 0 && scene.waypoints.length && readyCount < MAX_TILES * 0.7) {
    // Look ahead: prefetch what the next stop will show (and the stops an
    // auto-advancing chain of transition waypoints will pass through), so the
    // tiles are already there when the camera arrives.
    const saved = { x: cam.x, y: cam.y, s: cam.s, r: cam.r };
    requestOnly = true;
    let i = current;
    for (let hop = 0; hop < 5 && i >= 0; hop++) {
      if (hop > 0 || move) {
        const T = waypointTarget(scene.waypoints[i]);
        setCamAbout(T.cx, T.cy, T.s, T.r);
        for (const it of items) drawItem(it);
      }
      if (hop > 0 && !scene.waypoints[i].transition) break;
      i = firstEdgeFrom(i);
    }
    requestOnly = false;
    Object.assign(cam, saved);
  }
  pump(); evict();
  updateMask();
  // Keep the opening view covered until its tiles and meshes have arrived.
  if (coverEl && (stats.waiting === 0 || now - startTime > 10000)) {
    if (++quietFrames > 3) { coverEl.remove(); coverEl = null; }
  } else quietFrames = 0;
  acc += dt; accN++; worst = Math.max(worst, dt);
  if (acc >= 0.5) {
    let ready = 0; for (const e of tex.values()) if (e.state === 'ready') ready++;
    hudText =
      `fps ${(accN / acc).toFixed(0)}  worst ${(worst * 1000).toFixed(0)} ms  cpu-submit ${cpu.toFixed(1)} ms\n` +
      `draws ${stats.draws}  tiles ${stats.tilesDrawn}  tris ${Math.round(stats.tris).toLocaleString()}  culled ${stats.culled}/${items.length}\n` +
      `textures ${ready} (${(gpuBytes / 1048576).toFixed(0)} MB)  queue ${queue.length}+${loading}  stand-ins ${stats.fallback}  waiting ${stats.waiting}\n` +
      `meshes ${(meshBytes / 1048576).toFixed(1)} MB (${Math.round(meshTrisLoaded).toLocaleString()} tris)\n` +
      `waypoint ${current}/${scene.waypoints.length - 1}  log2 zoom ${(-Math.log2(cam.s)).toFixed(2)}  ${winW}x${winH}@${dpr}`;
    hud.textContent = hudText; acc = 0; accN = 0; worst = 0;
  }
  requestAnimationFrame(frame);
}

fetch(BASE + '/scene.json').then(r => r.json()).then(s => {
  scene = s;
  resize();
  prep(scene.root, { alpha: 1, parallax: null });
  if (scene.waypoints.length) { goTo(0, true); tickMove(0); }
  requestAnimationFrame(frame);
}).catch(err => { hud.textContent = 'failed to load scene: ' + err; });
