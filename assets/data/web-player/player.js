// Inkternity web reader. Plain WebGL2, no dependencies. Ships in the app at
// data/web-player/ and is copied into every web export.
// Draws the folder written by `inkternity --web-export-spike` with free
// pan/zoom/rotate and waypoint navigation, and reports the numbers we need
// (frame time, draw calls, GPU texture memory, load queue).
//
// Camera model is the app's: screenPx -> W = R(r) * px * s + (x, y), all doubles.
// "W" is the frame of ONE anchor at a time (see the anchors section): the scene
// file gives every position relative to an anchor, and the player rewrites them
// into the frame of the anchor nearest the camera, so the doubles stay small
// however deep the canvas goes.
'use strict';

const canvas = document.getElementById('c');
const hud = document.getElementById('hud');
const gl = canvas.getContext('webgl2', { antialias: true, alpha: false, premultipliedAlpha: true });
if (!gl) { hud.textContent = 'WebGL2 not available'; throw new Error('no webgl2'); }

const BASE = new URLSearchParams(location.search).get('scene') || '.';
// Every file is asked for with the export's build id, so a file kept from an
// earlier export (same name, other content) is never mixed into this one.
const VER = (window.INK_BUILD && !String(window.INK_BUILD).startsWith('{{')) ? '?v=' + window.INK_BUILD : '';
const U = path => BASE + '/' + path + VER;
const IS_MOBILE = /Android|iPhone|iPad|iPod/i.test(navigator.userAgent);
// Reader settings (WEB_EXPORT.md decision 6), kept between visits.
const settings = Object.assign({ sound: true, frame: true, detail: 0, memory: 1, ahead: true, stats: false },
  (() => { try { return JSON.parse(localStorage.getItem('inkReaderSettings') || '{}'); } catch { return {}; } })());
function saveSettings() { try { localStorage.setItem('inkReaderSettings', JSON.stringify(settings)); } catch { /* private mode */ } }
const BASE_TILES = IS_MOBILE ? 200 : 900;         // 512px RGBA tile ~= 1 MB on the GPU
let MAX_TILES = Math.round(BASE_TILES * settings.memory);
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

// Rigs and particles: textured triangles with a per-vertex premultiplied colour.
const dynProg = program(`#version 300 es
layout(location=0) in vec2 a_pos; layout(location=1) in vec2 a_uv; layout(location=2) in vec4 a_col;
out vec2 v_uv; out vec4 v_col;${XF}
void main() { v_uv = a_uv; v_col = a_col; gl_Position = place(a_pos); }`, `#version 300 es
precision mediump float; uniform sampler2D u_tex; uniform float u_alpha; in vec2 v_uv; in vec4 v_col; out vec4 o;
void main() { o = texture(u_tex, v_uv) * v_col * u_alpha; }`);
const dynVbo = gl.createBuffer(), dynIbo = gl.createBuffer();

const quadVbo = gl.createBuffer();
gl.bindBuffer(gl.ARRAY_BUFFER, quadVbo);
gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([0, 0, 1, 0, 0, 1, 1, 1]), gl.STATIC_DRAW);

// ---------- state ----------
let scene = null;
const cam = { x: 0, y: 0, s: 1, r: 0 };
let winW = 1, winH = 1, dpr = 1;
const stats = { draws: 0, tris: 0, tilesDrawn: 0, culled: 0, fallback: 0, waiting: 0, groups: 0 };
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
    fetch(U(e.file)).then(r => { if (!r.ok) throw new Error(r.status); return r.blob(); })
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
      .catch(() => {
        // A dropped connection should not leave a blurry patch for good: try again, twice.
        e.tries = (e.tries || 0) + 1;
        if (e.tries >= 3) { e.state = 'failed'; return; }
        e.state = 'retry';
        setTimeout(() => { if (e.state === 'retry') { e.state = 'queued'; queue.push(e); } }, 2500 * e.tries);
      })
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

// ---------- rigs + particles (WebAssembly build of the app's own runtimes) ----------
let RT = null, rtState = 'none';
const rtTex = new Map();        // runtime image slot -> WebGLTexture (null while decoding)
const fxLibs = new Map();       // .eff file -> promise of library id
const dynItems = [];            // every rig / particle item
const rtStats = { particles: 0, ms: 0 };
const BMP = { premultiplyAlpha: 'premultiply', colorSpaceConversion: 'none' };

function loadRuntime() {
  if (rtState !== 'none') return;
  rtState = 'loading';
  const s = document.createElement('script');
  s.src = U('ink-runtime.js');
  s.onload = () => InkRuntime({ locateFile: f => U(f) })
    .then(m => { RT = m; rtState = 'ready'; for (const [c, buf] of tessWaiting.splice(0)) tessellate(c, buf); },
          () => { rtState = 'failed'; });
  s.onerror = () => { rtState = 'failed'; };
  document.head.appendChild(s);
}
function texFromBitmap(bmp) {
  const t = gl.createTexture();
  gl.bindTexture(gl.TEXTURE_2D, t);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, bmp);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);     // as the app: linear, no mip levels
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
  gpuBytes += bmp.width * bmp.height * 4;
  return t;
}
function toHeap(buf) {
  const u8 = new Uint8Array(buf), p = RT._malloc(u8.length || 1);
  RT.HEAPU8.set(u8, p);
  return [p, u8.length];
}
// Particle shapes live inside the .eff; the runtime hands back their PNG bytes on first use.
function slotTex(slot) {
  if (rtTex.has(slot)) return rtTex.get(slot);
  rtTex.set(slot, null);
  const len = RT._img_png_len(slot);
  if (!len) return null;
  const p = RT._img_png(slot);
  createImageBitmap(new Blob([RT.HEAPU8.slice(p, p + len)], { type: 'image/png' }), BMP)
    .then(bmp => { rtTex.set(slot, texFromBitmap(bmp)); bmp.close(); });
  return null;
}
function loadRig(c) {
  c.rt = { state: 'loading' };
  Promise.all([
    fetch(U('fx/' + c.ske)).then(r => r.arrayBuffer()),
    fetch(U('fx/' + c.atlas)).then(r => r.arrayBuffer()),
    fetch(U('fx/' + c.tex)).then(r => r.blob()).then(b => createImageBitmap(b, BMP)),
  ]).then(([ske, atlas, bmp]) => {
    const [p1, n1] = toHeap(ske), [p2, n2] = toHeap(atlas);
    const id = RT._rig_create(p1, n1, p2, n2, bmp.width, bmp.height);
    RT._free(p1); RT._free(p2);
    if (id < 0) { bmp.close(); c.rt = { state: 'failed' }; return; }
    rtTex.set(RT._rig_image(id), texFromBitmap(bmp)); bmp.close();
    const names = [];
    for (let i = 0, n = RT._rig_anim_count(id); i < n; i++) names.push(RT.UTF8ToString(RT._rig_anim_name(id, i)));
    let clip = names.indexOf(c.clip);
    if (clip < 0) clip = names.length ? 0 : -1;          // "" = the rig's first clip
    c.rt = { state: 'ready', id, names, clip, seen: false };
    if (c.playMode === 0 && clip >= 0) RT._rig_play(id, clip, 0);     // AUTO: loop. ON_TOUCH: rest until tapped.
  }).catch(() => { c.rt = { state: 'failed' }; });
}
function loadFx(c) {
  c.rt = { state: 'loading' };
  if (!fxLibs.has(c.lib))
    fxLibs.set(c.lib, fetch(U('fx/' + c.lib)).then(r => r.arrayBuffer()).then(buf => {
      const [p, n] = toHeap(buf), id = RT._fx_lib_load(p, n);
      RT._free(p);
      return id;
    }));
  fxLibs.get(c.lib).then(lib => {
    if (lib < 0) { c.rt = { state: 'failed' }; return; }
    const n = RT.lengthBytesUTF8(c.effect) + 1, p = RT._malloc(n);
    RT.stringToUTF8(c.effect, p, n);
    const id = RT._fx_create(lib, p, c.localScale);
    RT._free(p);
    c.rt = id < 0 ? { state: 'failed' } : { state: 'ready', id, seen: false, lastVisible: false };
  }).catch(() => { c.rt = { state: 'failed' }; });
}
// Once a frame: advance rigs and particle simulations (same triggers as the desktop app).
function tickRuntime(dt) {
  if (!RT) return;
  const t0 = performance.now();
  rtStats.particles = 0;
  for (const it of dynItems) {
    const c = it.c, r = c.rt;
    if (!r || r.state !== 'ready') continue;
    if (c.t === 'rig') {
      if (c.touch) {
        if (r.clip >= 0) { RT._rig_play(r.id, r.clip, 1); r.ev = false; r.oneShot = true; r.oneClip = r.names[r.clip]; r.hold = c.playMode !== 0; }
        c.touch = false;
      }
      // An event's clip cuts over whatever is playing (EVENTS.md).
      if (c.evPlay) {
        const row = c.evPlay; c.evPlay = null;
        const ci = row.clip ? r.names.indexOf(row.clip) : r.clip;
        if (ci >= 0) { RT._rig_play(r.id, ci, row.loop ? 0 : 1); r.ev = true; r.oneShot = !row.loop; r.oneClip = r.names[ci]; r.hold = !!row.hold; }
      }
      const advancing = (r.ev || r.oneShot) ? !!RT._rig_is_playing(r.id)
                      : c.playMode === 0 ? c.playing !== false : RT._rig_is_playing(r.id);
      if (advancing) RT._rig_update(r.id, dt);
      if (r.oneShot && !RT._rig_is_playing(r.id)) {            // a play-once clip has just finished
        r.oneShot = false;
        if (!r.hold) { r.ev = false; if (c.playMode === 0 && r.clip >= 0) RT._rig_play(r.id, r.clip, 0); }
        if (c.fireEnd) { fireRows(c.fireEnd[r.oneClip], 1); fireRows(c.fireEnd[''], 1); }   // per clip; '' = any clip
      }
      r.seen = false;
    } else {
      const gated = it.fxg && !it.fxg.open && c.playMode === 0;   // Anim-FX group too small on screen
      if (gated && RT._fx_started(r.id)) RT._fx_stop(r.id);
      const visible = r.seen && !gated; r.seen = false;
      if (it.fxg && it.fxg.mp) driveFx(it);
      const became = visible && !r.lastVisible; r.lastVisible = visible;
      if (c.evStop) { RT._fx_stop(r.id); c.evStop = false; c.touch = false; }
      else if (c.touch) { RT._fx_play(r.id); c.touch = false; }
      else if (c.playMode === 0 && became && (!RT._fx_started(r.id) || RT._fx_done(r.id))) RT._fx_play(r.id);
      RT._fx_update(r.id, dt);
      rtStats.particles += RT._fx_particles(r.id);
    }
  }
  rtStats.ms = performance.now() - t0;
}
// Anim-FX group: every effect in it is moved by the group's motion-path offset
// (port of update_flipbook_playback's Anim-FX branch and drive_anim_fx).
function tickFxGroups(dt) {
  for (const g of fxGroups) {
    if (g.minPx > 0) {
      const b = screenBounds(xform({ x: 0, y: 0, s: 1, r: 0 }, g.parallax ? parallaxCam(g.parallax) : cam), g.bb);
      const vis = !(b[2] < 0 || b[3] < 0 || b[0] > winW || b[1] > winH);
      const px = vis ? Math.max(b[2] - b[0], b[3] - b[1]) : 0;
      g.open = px >= (g.open ? g.minPx * 0.8 : g.minPx);
    } else g.open = true;
    g.dx = 0; g.dy = 0;
    if (!g.mp) continue;
    if (!g.open) { g.pathT = 0; g.pathRev = false; continue; }   // park at the painted position
    advancePath(g, dt);
    const smp = pathSample(g.mp, g.pathT), xf = g.mp.xf;
    const lx = smp.pos[0] - g.mp.points[0], ly = smp.pos[1] - g.mp.points[1];
    const cs = Math.cos(xf.r), sn = Math.sin(xf.r);
    g.dx = (cs * lx - sn * ly) * xf.s; g.dy = (sn * lx + cs * ly) * xf.s;   // offset in W
  }
}
function driveFx(it) {
  const c = it.c, g = it.fxg;
  const cs = Math.cos(c.xf.r), sn = Math.sin(c.xf.r);
  const lx = (cs * g.dx + sn * g.dy) / c.xf.s, ly = (-sn * g.dx + cs * g.dy) / c.xf.s;   // W -> component-local
  const inv = c.localScale ? 1 / c.localScale : 0;
  RT._fx_set_offset(c.rt.id, lx * inv, ly * inv);
  // Grow the box (never shrink) so the travelling effect is not culled or cropped.
  const need = Math.hypot(lx, ly) + c.radius;
  if (need > it.lb[2] * 1.05) it.lb = [-need, -need, need, need];
}
// Draws the runtime's current draw list for one rig or effect.
function drawDyn(it, X, alpha) {
  const c = it.c, r = c.rt;
  const n = c.t === 'rig' ? RT._rig_build(r.id) : RT._fx_build(r.id);
  if (!n) return;
  const verts = new Float32Array(RT.HEAPF32.buffer, RT._out_verts(), RT._out_vert_floats());
  const idx = new Uint32Array(RT.HEAPU32.buffer, RT._out_indices(), RT._out_index_count());
  const bt = new Int32Array(RT.HEAP32.buffer, RT._out_batches(), n * 4);
  use(dynProg, X);
  gl.bindBuffer(gl.ARRAY_BUFFER, dynVbo); gl.bufferData(gl.ARRAY_BUFFER, verts, gl.STREAM_DRAW);
  gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, dynIbo); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, idx, gl.STREAM_DRAW);
  gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 32, 0);
  gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 2, gl.FLOAT, false, 32, 8);
  gl.enableVertexAttribArray(2); gl.vertexAttribPointer(2, 4, gl.FLOAT, false, 32, 16);
  gl.uniform1f(dynProg.u.u_alpha, alpha);
  for (let b = 0; b < n; b++) {
    const t = slotTex(bt[b * 4]);
    if (!t) { stats.waiting++; continue; }
    gl.blendFunc(gl.ONE, bt[b * 4 + 1] === 1 ? gl.ONE : gl.ONE_MINUS_SRC_ALPHA);      // additive / normal
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.drawElements(gl.TRIANGLES, bt[b * 4 + 3], gl.UNSIGNED_INT, bt[b * 4 + 2] * 4);
    stats.draws++; stats.tris += bt[b * 4 + 3] / 3;
  }
  gl.blendFunc(gl.ONE, gl.ONE_MINUS_SRC_ALPHA);
  gl.disableVertexAttribArray(1); gl.disableVertexAttribArray(2);
}
// Particles of one layer are drawn into an off-screen layer first, then that layer is
// placed over the picture. This is what the app does, and it matters for additive
// (glow) particles: they add up among themselves, not against the art underneath.
let fxFbo = null, fxRun = null;
function beginFxLayer() {
  if (!fxFbo || fxFbo.w !== canvas.width || fxFbo.h !== canvas.height) {
    if (fxFbo) { gl.deleteTexture(fxFbo.tex); gl.deleteFramebuffer(fxFbo.fb); }
    const t = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, canvas.width, canvas.height, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    const fb = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);
    fxFbo = { tex: t, fb, w: canvas.width, h: canvas.height };
  }
  gl.bindFramebuffer(gl.FRAMEBUFFER, fxFbo.fb);
  gl.clearColor(0, 0, 0, 0); gl.clear(gl.COLOR_BUFFER_BIT);
  fxRun.begun = true;
}
function drawFxRun(a, b) {
  fxRun = { begun: false };
  for (let k = a; k <= b; k++) drawItem(items[k]);
  if (fxRun.begun) {
    bindTarget();
    use(texProg, { m: [1, 0, 0, 1], t: [0, 0] }); bindQuad();
    gl.bindTexture(gl.TEXTURE_2D, fxFbo.tex);
    gl.uniform4f(texProg.u.u_rect, 0, 0, winW, winH);
    gl.uniform4f(texProg.u.u_uv, 0, 1, 1, 0);
    gl.uniform1f(texProg.u.u_alpha, items[a].alpha);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    stats.draws++;
  }
  fxRun = null;
}
// ---------- events (EVENTS.md): the same rules as the app's dispatcher ----------
// Rows are [eventId, delaySeconds]. Rigs listen; waypoints, taps and clip ends fire.
const MAX_EVENT_CHAIN = 32, EVENT_TAPPED = 4294967295;
let pendingEvents = [], arrivedAt = -1;
function fireRows(rows, depth) { if (rows) for (const [id, delay] of rows) fireEvent(id, delay, depth); }
function fireEvent(id, delay, depth) {
  if (!id) return;
  if (delay > 0) pendingEvents.push({ id, left: delay, depth }); else dispatchEvent(id, depth);
}
function dispatchEvent(id, depth) {
  if (depth > MAX_EVENT_CHAIN) return;
  eventSound(id);
  for (const it of dynItems) {
    const c = it.c;
    if (c.t === 'fx') {                      // particle effects: stop wins over start
      if (c.stopOn && c.stopOn.includes(id)) c.evStop = true;
      else if (c.startOn && c.startOn.includes(id)) c.touch = true;
      continue;
    }
    if (c.t !== 'rig' || !c.listen) continue;
    const row = c.listen.find(r => r.e === id);
    if (row) c.evPlay = row;                 // picked up by tickRuntime, also if the rig is still loading
  }
  for (const fb of flipbooks) {              // flip-books: play from the first frame, or stop and reset
    if (fb.cfg.stopOn === id) { fb.playing = false; fb.t = 0; fb.pathT = 0; fb.pathRev = false; fb.frame = fb.cfg.invert ? fb.n - 1 : 0; }
    else if (fb.cfg.playOn === id) { fb.t = 0; fb.playing = true; fb.pathT = 0; fb.pathRev = false; }
  }
  // "Go to waypoint": the first waypoint that asks for this event takes the reader.
  const go = scene.waypoints.findIndex(n => n.goOn && n.goOn.includes(id));
  if (go >= 0 && go !== current) navigateTo(go);
}
function tickEvents(dt) {
  if (!pendingEvents.length) return;
  const due = [];
  pendingEvents = pendingEvents.filter(p => { p.left -= dt; if (p.left > 0) return true; due.push(p); return false; });
  for (const p of due) dispatchEvent(p.id, p.depth);
}
function onArrived() {
  if (arrivedAt === current) return;
  arrivedAt = current;
  overlayEl.classList.add('settled');        // the forward buttons fade in
  fireRows(scene.waypoints[current].onArrive, 0);
}
function onLeaving() {
  pendingEvents = [];                        // delayed events must not fire into a scene already left
  overlayEl.classList.remove('settled');     // hide the forward buttons until the next arrival
  if (arrivedAt < 0) return;
  const n = scene.waypoints[arrivedAt]; arrivedAt = -1;
  fireRows(n.onLeave, 0);
}

// A tap replays "on touch" rigs and effects under the pointer.
function tapAt(px, py) {
  for (let i = dynItems.length - 1; i >= 0; i--) {
    const it = dynItems[i], c = it.c;
    // A tap fires a rig's "when tapped" events whatever its play mode; the
    // on-touch play is separate and unchanged.
    const fires = c.t === 'rig' && c.fireTap;
    const tapRow = c.t === 'rig' && c.listen && c.listen.find(r => r.e === EVENT_TAPPED);   // a clip set to play "when tapped"
    if ((c.playMode !== 1 && !fires && !tapRow) || !c.rt || c.rt.state !== 'ready') continue;
    const b = screenBounds(xform(c.xf, it.parallax ? parallaxCam(it.parallax) : cam), it.lb);
    if (px >= b[0] && px <= b[2] && py >= b[1] && py <= b[3]) {
      if (c.playMode === 1) c.touch = true;
      if (tapRow) c.evPlay = tapRow;
      if (fires) fireRows(c.fireTap, 0);
      return true;
    }
  }
  // Tap-triggered flip-books (re)start from their first frame; the box is the group's
  // content at its painted position, as in the app (the app tests the exact outlines).
  let hit = false;
  for (const fb of flipbooks) {
    if (fb.cfg.trigger !== 1) continue;
    const b = screenBounds(xform({ x: 0, y: 0, s: 1, r: 0 }, fb.parallax ? parallaxCam(fb.parallax) : cam), fb.bb);
    if (px >= b[0] && px <= b[2] && py >= b[1] && py <= b[3]) {
      fb.t = 0; fb.playing = true; fb.pathT = 0; fb.pathRev = false; hit = true;
    }
  }
  return hit;
}

// ---------- anchors (WEB_EXPORT.md decision 4) ----------
// An anchor is an exact point and unit on the app's integer lattice: origin
// (X, Y) * 2^e, unit 2^e. Positions in the file are {a, x, y, s}: anchor index,
// offset and scale in that anchor's units. rebase(f) rewrites every position in
// place into anchor f's frame; differences between anchors are taken in exact
// integers, so nothing near the camera loses precision.
let anchors = [], frameA = 0, relF = [];
const anchored = [];      // {o: {a, x, y, s} as loaded, set(x, y, s)}
const frameBoxes = [];    // {a, src: box in anchor a's frame, bb: the live box in W}
// big * 2^-sh as a double, for any size of big.
function bigScaled(big, sh) {
  const neg = big < 0n; if (neg) big = -big;
  const bits = big.toString(2).length, drop = Math.max(0, bits - 64);
  const v = Number(big >> BigInt(drop)) * Math.pow(2, drop - sh);
  return neg ? -v : v;
}
// Anchor i expressed in anchor f's frame: origin (x, y) and unit k.
function anchorRel(i, f) {
  const A = anchors[i], B = anchors[f], m = Math.min(A.e, B.e);
  const sa = BigInt(A.e - m), sb = BigInt(B.e - m);
  return { x: bigScaled((A.X << sa) - (B.X << sb), B.e - m), y: bigScaled((A.Y << sa) - (B.Y << sb), B.e - m), k: Math.pow(2, A.e - B.e) };
}
function registerXf(o, set) { anchored.push({ o: { a: o.a, x: o.x, y: o.y, s: o.s }, set }); }
function rebase(f) {
  const old = anchorRel(frameA, f);
  if (!isFinite(old.x) || !isFinite(old.y) || !isFinite(old.k) || old.k === 0) return false;
  relF = anchors.map((_, i) => anchorRel(i, f));
  for (const e of anchored) {
    const R = relF[e.o.a];
    const x = R.x + R.k * e.o.x, y = R.y + R.k * e.o.y, sc = R.k * e.o.s;
    // Too far to express (hundreds of zoom doublings away): scale 0 = never drawn.
    if (isFinite(x) && isFinite(y) && isFinite(sc)) e.set(x, y, sc); else e.set(0, 0, 0);
  }
  for (const b of frameBoxes) {
    const R = relF[b.a];
    for (let i = 0; i < 4; i++) b.bb[i] = (i % 2 ? R.y : R.x) + R.k * b.src[i];
  }
  const conv = (x, y) => [old.x + old.k * x, old.y + old.k * y];
  [cam.x, cam.y] = conv(cam.x, cam.y); cam.s *= old.k;
  if (move) {
    [move.sx, move.sy] = conv(move.sx, move.sy); move.s0 *= old.k;
    [move.T.cx, move.T.cy] = conv(move.T.cx, move.T.cy); move.T.s *= old.k;
  }
  frameA = f;
  return true;
}
// While the reader moves freely, hop to the anchor that suits the camera best
// once the current one is a poor fit (camera far from its origin or scale).
const FRAME_SCALE_BITS = 9, FRAME_REACH = Math.pow(2, 21);
function frameCost(R) {      // how badly the camera fits an anchor given in the current frame
  if (!(R.k > 0) || !isFinite(R.k)) return Infinity;
  if (Math.abs(cam.x - R.x) / R.k > FRAME_REACH || Math.abs(cam.y - R.y) / R.k > FRAME_REACH) return Infinity;
  return Math.abs(Math.log2(cam.s / R.k));
}
function tickFrame() {
  if (move || anchors.length < 2) return;
  const here = frameCost(relF[frameA]);
  if (here <= FRAME_SCALE_BITS) return;
  let best = -1, bestCost = here - 2;
  for (let i = 0; i < anchors.length; i++) {
    const c = frameCost(relF[i]);
    if (c < bestCost) { best = i; bestCost = c; }
  }
  if (best >= 0) rebase(best);
}
function loadAnchors() {
  if (scene.version !== 1) throw new Error('this player reads scene version 1, the file is version ' + scene.version);
  anchors = scene.anchors.map(a => ({ e: a.e, X: BigInt(a.x), Y: BigInt(a.y) }));
  const reg = xf => registerXf(xf, (x, y, sc) => { xf.x = x; xf.y = y; xf.s = sc; });
  const walk = node => {
    if (node.motionPath) reg(node.motionPath.xf);
    if (node.parallaxGroup) {
      const g = node.parallaxGroup;
      registerXf({ a: g.a, x: g.ax, y: g.ay, s: g.refScale }, (x, y, sc) => { g.ax = x; g.ay = y; g.refScale = sc; });
    }
    for (const c of node.components || []) if (c.xf) reg(c.xf);
    for (const k of node.children || []) walk(k);
  };
  walk(scene.root);
  for (const n of scene.waypoints) { n.camA = n.cam.a; reg(n.cam); }
  reg(scene.home);
  frameA = scene.waypoints.length ? scene.waypoints[0].cam.a : scene.home.a;
  relF = anchors.map((_, i) => anchorRel(i, frameA));
  rebase(frameA);
}

// ---------- scene prep ----------
const items = [];        // flattened, in draw order (bottom first)
const flipbooks = [];
const fxGroups = [];
let meshBytes = 0, meshTrisLoaded = 0;

function localBounds(c) {
  if (c.t === 'raster') return [c.ox, c.oy, c.ox + c.w, c.oy + c.h];
  if (c.t === 'mesh') return c.bb;
  if (c.t === 'image') return [Math.min(c.p1[0], c.p2[0]), Math.min(c.p1[1], c.p2[1]), Math.max(c.p1[0], c.p2[0]), Math.max(c.p1[1], c.p2[1])];
  // A rig starts with its stored box and switches to its real pose bounds once it has drawn.
  if (c.t === 'rig') return [c.pos[0] - c.half[0] * c.scale, c.pos[1] - c.half[1] * c.scale, c.pos[0] + c.half[0] * c.scale, c.pos[1] + c.half[1] * c.scale];
  if (c.t === 'fx') return [-c.radius, -c.radius, c.radius, c.radius];
  return null;
}
function toW(xf, lx, ly) {
  const cs = Math.cos(xf.r), sn = Math.sin(xf.r);
  return [xf.x + (cs * lx - sn * ly) * xf.s, xf.y + (sn * lx + cs * ly) * xf.s];
}
// A layer or folder with opacity below 1 or a blend mode is composited as ONE
// picture, as the app does (it draws every layer into its own off-screen layer).
// Fading each element separately would let overlapping elements show through one
// another. Such a group is drawn off-screen and laid down in one go; the list
// gets a begin and an end marker around its items.
// Blend modes the GPU can do directly (Skia numbering). Others draw as normal.
const BLEND = { 12: [gl.ONE, gl.ONE], 14: [gl.ONE, gl.ONE_MINUS_SRC_COLOR], 24: [gl.DST_COLOR, gl.ONE_MINUS_SRC_ALPHA] };   // plus, screen, multiply
function prep(node, ctx) {
  if (!node.visible || node.kind === 1) return;            // hidden, or SKETCH kind
  const start = items.length;
  prepNode(node, ctx);
  const count = items.length - start, blend = BLEND[node.blend] || null;
  if (!count) return;
  if ((node.alpha < 1 && count > 1) || blend) {
    const begin = { g: 'begin', c: { t: 'group' }, alpha: node.alpha, blend, end: 0, name: node.name };
    items.splice(start, 0, begin);
    items.push({ g: 'end', c: { t: 'group' }, begin });
    begin.count = count;
  } else {
    for (let i = start; i < items.length; i++) items[i].alpha *= node.alpha;
  }
}
function prepNode(node, ctx) {
  ctx = Object.assign({}, ctx);
  if (node.parallaxGroup) ctx.parallax = node.parallaxGroup;
  if (node.children) {
    let fb = null;
    if (node.flipbook && node.flipbook.fps > 0 && node.children.length > 1) {
      fb = { cfg: node.flipbook, n: node.children.length, frame: 0, t: 0, playing: false, onScreen: false,
             bb: [Infinity, Infinity, -Infinity, -Infinity], name: node.name,
             mp: node.motionPath && node.motionPath.points.length >= 4 ? node.motionPath : null, pathT: 0, pathRev: false, parallax: null };
      flipbooks.push(fb);
      frameBoxes.push({ a: frameA, src: null, bb: fb.bb });
    }
    if (node.animFx) {
      const mp = node.motionPath && node.motionPath.points.length >= 4 ? node.motionPath : null;
      ctx.fxg = { mp, pathT: 0, pathRev: false, minPx: node.animFxMinPx || 0, open: true, dx: 0, dy: 0,
                  bb: [Infinity, Infinity, -Infinity, -Infinity], parallax: null, name: node.name };
      fxGroups.push(ctx.fxg);
      frameBoxes.push({ a: frameA, src: null, bb: ctx.fxg.bb });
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
    const it = { c, lb, layer: node, alpha: ctx.alpha, fb: ctx.fb || null, fbIndex: ctx.fbIndex || 0,
                 parallax: depth !== 0 && ctx.parallax ? { g: ctx.parallax, depth } : null };
    // A group's trigger box is tested with the camera its content is drawn with.
    if (ctx.fxg && !ctx.fxg.parallax) ctx.fxg.parallax = it.parallax;
    if (it.fb && !it.fb.parallax) it.fb.parallax = it.parallax;
    if (ctx.fxg) {
      it.fxg = ctx.fxg;
      for (const [lx, ly] of [[lb[0], lb[1]], [lb[2], lb[1]], [lb[0], lb[3]], [lb[2], lb[3]]]) {
        const [wx, wy] = toW(c.xf, lx, ly), bb = ctx.fxg.bb;
        bb[0] = Math.min(bb[0], wx); bb[1] = Math.min(bb[1], wy); bb[2] = Math.max(bb[2], wx); bb[3] = Math.max(bb[3], wy);
      }
    }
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
    if (c.t === 'rig' || c.t === 'fx') { dynItems.push(it); loadRuntime(); }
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
// Vector strokes arrive as points; the triangles are built here by the app's own
// tessellation code in the runtime module, so they match the desktop exactly.
const tessStats = { ms: 0, strokes: 0, bytes: 0 };
function tessellate(c, buf) {
  const t0 = performance.now();
  const n = new Uint32Array(buf, 0, 1)[0];
  const metaBytes = n * 24, ptsBytes = buf.byteLength - 4 - metaBytes;
  const pMeta = RT._malloc(metaBytes), pPts = RT._malloc(Math.max(4, ptsBytes));
  RT.HEAPU8.set(new Uint8Array(buf, 4, metaBytes), pMeta);
  RT.HEAPU8.set(new Uint8Array(buf, 4 + metaBytes, ptsBytes), pPts);
  const floats = RT._tess_strokes(pPts, pMeta, n);
  RT._free(pMeta); RT._free(pPts);
  // Views are taken after the call: the module's memory may have grown.
  const verts = new Float32Array(RT.HEAPF32.buffer, RT._tess_verts(), floats);
  const counts = new Uint32Array(RT.HEAPU32.buffer, RT._tess_counts(), n);
  const start = new Uint32Array(n + 1);
  for (let i = 0; i < n; i++) start[i + 1] = start[i] + counts[i];
  for (const b of c.batches) { b.first = start[b.s0]; b.count = start[b.s0 + b.sn] - b.first; }
  const vbo = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
  gl.bufferData(gl.ARRAY_BUFFER, verts, gl.STATIC_DRAW);
  c.mesh = { state: 'ready', vbo };
  meshBytes += floats * 4; meshTrisLoaded += floats / 6;
  tessStats.ms += performance.now() - t0; tessStats.strokes += n; tessStats.bytes += buf.byteLength;
}
const tessWaiting = [];      // point files that arrived before the runtime module
function loadMesh(c) {
  c.mesh = { state: 'loading' };
  if (c.points) {
    loadRuntime();
    fetch(U('mesh/' + c.f)).then(r => r.arrayBuffer()).then(buf => {
      if (RT) tessellate(c, buf); else tessWaiting.push([c, buf]);
    }).catch(() => { c.mesh = { state: 'failed' }; });
    return;
  }
  fetch(U('mesh/' + c.f)).then(r => r.arrayBuffer()).then(buf => {
    const vbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
    gl.bufferData(gl.ARRAY_BUFFER, buf, gl.STATIC_DRAW);
    c.mesh = { state: 'ready', vbo };
    meshBytes += buf.byteLength; meshTrisLoaded += buf.byteLength / 24;
  }).catch(() => { c.mesh = { state: 'failed' }; });
}

// True if anything of the group that starts at items[i] would be drawn.
function groupVisible(i) {
  for (let k = i + 1, depth = 0; k < items.length; k++) {
    const it = items[k];
    if (it.g === 'begin') { depth++; continue; }
    if (it.g === 'end') { if (depth-- === 0) return false; continue; }
    const cm = it.parallax ? parallaxCam(it.parallax) : cam;
    let X = xform(it.c.xf, cm);
    if (it.fb && it.fb.mp) X = applyPath(X, it.fb, cm);
    if (!(X.k >= 1 / (1 << MIN_SHIFT_BEFORE_DISAPPEAR))) continue;
    const sb = screenBounds(X, it.lb);
    if (!(sb[2] < 0 || sb[3] < 0 || sb[0] > winW || sb[1] > winH)) return true;
  }
  return false;
}
function groupEnd(i) {       // index of the end marker of the group starting at items[i]
  for (let k = i + 1, depth = 0; k < items.length; k++) {
    if (items[k].g === 'begin') depth++;
    else if (items[k].g === 'end' && depth-- === 0) return k;
  }
  return items.length - 1;
}
const targets = [];          // off-screen targets of the groups being drawn, innermost last
const targetPool = [];
function makeTarget() {
  const t = gl.createTexture();
  gl.bindTexture(gl.TEXTURE_2D, t);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, canvas.width, canvas.height, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
  const fb = gl.createFramebuffer();
  gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
  gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);
  return { tex: t, fb, w: canvas.width, h: canvas.height };
}
function bindTarget() { gl.bindFramebuffer(gl.FRAMEBUFFER, targets.length ? targets[targets.length - 1].fb : null); }
function beginGroup() {
  const d = targets.length;
  let t = targetPool[d];
  if (!t || t.w !== canvas.width || t.h !== canvas.height) {
    if (t) { gl.deleteTexture(t.tex); gl.deleteFramebuffer(t.fb); }
    t = targetPool[d] = makeTarget();
  }
  targets.push(t); bindTarget();
  gl.clearColor(0, 0, 0, 0); gl.clear(gl.COLOR_BUFFER_BIT);
}
function endGroup(begin) {
  const t = targets.pop(); bindTarget();
  use(texProg, { m: [1, 0, 0, 1], t: [0, 0] }); bindQuad();
  gl.bindTexture(gl.TEXTURE_2D, t.tex);
  gl.uniform4f(texProg.u.u_rect, 0, 0, winW, winH);
  gl.uniform4f(texProg.u.u_uv, 0, 1, 1, 0);
  gl.uniform1f(texProg.u.u_alpha, begin.alpha);
  if (begin.blend) gl.blendFunc(begin.blend[0], begin.blend[1]);
  gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
  if (begin.blend) gl.blendFunc(gl.ONE, gl.ONE_MINUS_SRC_ALPHA);
  stats.draws++; stats.groups++;
}
function drawItem(it) {
  if (it.g) return;
  if (it.fb && it.fb.frame !== it.fbIndex && !requestOnly) {
    // Hidden flip-book frame: fetch its tiles now so it is sharp the first time it shows.
    if (!it.fb.onScreen) return;
    requestOnly = true; drawItem(it); requestOnly = false;
    return;
  }
  const cm = it.parallax ? parallaxCam(it.parallax) : cam;
  let X = xform(it.c.xf, cm);
  if (it.fb && it.fb.mp) X = applyPath(X, it.fb, cm);
  if (X.k < 1 / (1 << MIN_SHIFT_BEFORE_DISAPPEAR)) { stats.culled++; return; }
  const sb = screenBounds(X, it.lb);
  if (sb[2] < 0 || sb[3] < 0 || sb[0] > winW || sb[1] > winH) { stats.culled++; return; }
  if (Math.max(sb[2] - sb[0], sb[3] - sb[1]) < 0.5) { stats.culled++; return; }
  const c = it.c;
  if (c.t === 'raster') {
    use(texProg, X); bindQuad();
    const pxScale = X.k * dpr;                       // device px per level-0 px
    let L = Math.floor(Math.log2(1 / Math.max(pxScale, 1e-9)) + 0.5 + settings.detail);   // tiles shown at 0.71x..1.41x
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
  } else if (c.t === 'rig' || c.t === 'fx') {
    if (!RT) { if (rtState === 'loading' && !requestOnly) stats.waiting++; return; }
    if (!c.rt) (c.t === 'rig' ? loadRig : loadFx)(c);
    if (c.rt.state !== 'ready') { if (c.rt.state === 'loading' && !requestOnly) stats.waiting++; return; }
    if (requestOnly) return;
    c.rt.seen = true;                                  // on screen: what the play triggers read
    if (c.t === 'rig') {
      // The rig draws at translate(pos) * scale(scale) inside its element's space.
      const X2 = { m: [X.m[0] * c.scale, X.m[1] * c.scale, X.m[2] * c.scale, X.m[3] * c.scale],
                   t: [X.m[0] * c.pos[0] + X.m[2] * c.pos[1] + X.t[0], X.m[1] * c.pos[0] + X.m[3] * c.pos[1] + X.t[1]] };
      drawDyn(it, X2, it.alpha);
      const bp = RT._rig_bounds(c.rt.id);
      if (bp) {
        const b = new Float32Array(RT.HEAPF32.buffer, bp, 4);
        it.lb = [c.pos[0] + b[0] * c.scale, c.pos[1] + b[1] * c.scale, c.pos[0] + b[2] * c.scale, c.pos[1] + b[3] * c.scale];
      }
    } else {
      if (fxRun && !fxRun.begun && RT._fx_started(c.rt.id)) beginFxLayer();
      if (!fxRun || fxRun.begun) drawDyn(it, X, fxRun ? 1 : it.alpha);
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
    if (fb.cfg.trigger === 1 || fb.cfg.trigger === 2) {  // ON_TOUCH (tapAt) / EVENTS only: once started, runs per style
      if (fb.playing) stepFlipbook(fb, dt);
      continue;
    }
    // AUTO trigger: (re)start on the rising edge of "on screen and big enough".
    const X = xform({ x: 0, y: 0, s: 1, r: 0 }, fb.parallax ? parallaxCam(fb.parallax) : cam);
    const b = screenBounds(X, fb.bb);
    const visible = !(b[2] < 0 || b[3] < 0 || b[0] > winW || b[1] > winH);
    const px = visible ? Math.max(b[2] - b[0], b[3] - b[1]) : 0;
    const minPx = fb.cfg.minPx;
    const on = minPx <= 0 ? px > 0 : px >= (fb.onScreen ? minPx * 0.8 : minPx);
    if (on && !fb.onScreen) { fb.t = 0; fb.playing = true; fb.pathT = 0; fb.pathRev = false; }
    fb.onScreen = on;
    if (!on || !fb.playing) continue;
    stepFlipbook(fb, dt);
  }
}
function stepFlipbook(fb, dt) {
  fb.t += dt;
  if (fb.mp) advancePath(fb, dt);
  const step = Math.floor(fb.t * fb.cfg.fps), n = fb.n;
  let i;
  if (fb.cfg.style === 0) i = Math.min(step, n - 1);                       // ONCE
  else if (fb.cfg.style === 2) { const m = step % (2 * n - 2); i = m < n ? m : 2 * n - 2 - m; }   // PING_PONG
  else i = step % n;                                                       // LOOP
  fb.frame = fb.cfg.invert ? n - 1 - i : i;
}

// ---------- motion path (port of MotionPath::advance / sample and the flip-book draw transform) ----------
function pathTotal(mp) { let t = 0; for (const s of mp.seconds) if (s > 0) t += s; return t; }
function advancePath(fb, dt) {
  const total = pathTotal(fb.mp);
  if (total <= 0) return;
  const style = fb.mp.style;                     // 0 once, 1 loop, 2 ping-pong
  if (style === 0) fb.pathT = Math.min(total, fb.pathT + dt);
  else if (style === 1) fb.pathT = (fb.pathT + dt) % total;
  else {
    fb.pathT += fb.pathRev ? -dt : dt;
    if (fb.pathT > total) { fb.pathT = 2 * total - fb.pathT; fb.pathRev = true; }
    else if (fb.pathT < 0) { fb.pathT = -fb.pathT; fb.pathRev = false; }
    fb.pathT = Math.min(total, Math.max(0, fb.pathT));
  }
}
function pathSample(mp, elapsed) {
  const n = mp.points.length / 2;
  const P = i => [mp.points[i * 2], mp.points[i * 2 + 1]];
  const C = (a, i) => (a && i * 2 + 1 < a.length) ? [a[i * 2], a[i * 2 + 1]] : [0, 0];
  const secs = i => { const v = i < mp.seconds.length ? mp.seconds[i] : 1; return v > 0 ? v : 0; };
  const e = Math.min(pathTotal(mp), Math.max(0, elapsed));
  let seg = n - 2, segStart = 0, segLen = secs(n - 1), cum = 0;
  for (let i = 0; i + 1 < n; i++) {
    const len = secs(i + 1);
    if (e <= cum + len || i + 1 === n - 1) { seg = i; segStart = cum; segLen = len; break; }
    cum += len;
  }
  const u = Math.min(1, Math.max(0, segLen > 0 ? (e - segStart) / segLen : 0));
  const eu = bezier(EASING[seg < mp.easing.length ? mp.easing[seg] : 1] || EASING[1], u);
  const p0 = P(seg), p3 = P(seg + 1), cOut = C(mp.out, seg), cIn = C(mp.in, seg + 1);
  const curved = cOut[0] !== 0 || cOut[1] !== 0 || cIn[0] !== 0 || cIn[1] !== 0;
  const tangent = (sg, t) => {
    const a = P(sg), d = P(sg + 1), o = C(mp.out, sg), ii = C(mp.in, sg + 1);
    if (!(o[0] || o[1] || ii[0] || ii[1])) return [d[0] - a[0], d[1] - a[1]];
    const c1 = [a[0] + o[0], a[1] + o[1]], c2 = [d[0] + ii[0], d[1] + ii[1]], mt = 1 - t;
    return [0, 1].map(k => 3 * mt * mt * (c1[k] - a[k]) + 6 * mt * t * (c2[k] - c1[k]) + 3 * t * t * (d[k] - c2[k]));
  };
  let pos;
  if (curved) {
    const c1 = [p0[0] + cOut[0], p0[1] + cOut[1]], c2 = [p3[0] + cIn[0], p3[1] + cIn[1]], mt = 1 - eu;
    pos = [0, 1].map(k => mt * mt * mt * p0[k] + 3 * mt * mt * eu * c1[k] + 3 * mt * eu * eu * c2[k] + eu * eu * eu * p3[k]);
  } else pos = [p0[0] + (p3[0] - p0[0]) * eu, p0[1] + (p3[1] - p0[1]) * eu];
  const at = (a, i, dflt) => i < a.length ? a[i] : dflt;
  const s0 = at(mp.scale, seg, 1), s1 = at(mp.scale, seg + 1, 1);
  const r0 = at(mp.rotation, seg, 0), r1 = at(mp.rotation, seg + 1, 0);
  const rFactor = r0 + (r1 - r0) * eu;
  let rot = 0;
  if (rFactor !== 0) {
    const ang = v => (v[0] * v[0] + v[1] * v[1] > 1e-12) ? Math.atan2(v[1], v[0]) : 0;
    rot = rFactor * (ang(tangent(seg, u)) - ang(tangent(0, 0)));
  }
  return { pos, scale: s0 + (s1 - s0) * eu, rot };
}
// The whole flip-book travels its path: rotate + scale about the sampled point,
// and shift so the group's start point follows it. Works in screen space, as the app does.
function applyPath(X, fb, cm) {
  const mp = fb.mp, smp = pathSample(mp, fb.pathT);
  const PX = xform(mp.xf, cm);
  const scr = p => [PX.m[0] * p[0] + PX.m[2] * p[1] + PX.t[0], PX.m[1] * p[0] + PX.m[3] * p[1] + PX.t[1]];
  const start = scr([mp.points[0], mp.points[1]]), cur = scr(smp.pos);
  const c = Math.cos(smp.rot) * smp.scale, s = Math.sin(smp.rot) * smp.scale;
  // S = scale * rotation; p' = cur + S * (p + delta - cur), delta = cur - start  =>  p' = cur + S * (p - start)
  const m = [c * X.m[0] - s * X.m[1], s * X.m[0] + c * X.m[1], c * X.m[2] - s * X.m[3], s * X.m[2] + c * X.m[3]];
  const dx = X.t[0] - start[0], dy = X.t[1] - start[1];
  return { m, t: [cur[0] + c * dx - s * dy, cur[1] + s * dx + c * dy], k: X.k * smp.scale };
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
let guided = true, maskOn = settings.frame, aspect = 1;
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
  // Work in the frame of the finer end of the move: errors then stay small
  // compared with what is on screen all the way through.
  const dest = scene.waypoints[index];
  const destA = dest.camA;
  if (destA !== frameA && (instant || dest.cam.s < cam.s)) { move = null; rebase(destA); }
  const n = scene.waypoints[index], T = waypointTarget(n);
  const [sx, sy] = camCenter(cam);
  onLeaving();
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
    applyAudioRule(current);                             // sound changes on arrival, not on departure
    onArrived();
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
// Pointer position in the stage's own coordinates (the stage may be turned a quarter).
const ex = e => turned ? e.clientY : e.clientX, ey = e => turned ? innerWidth - e.clientX : e.clientY;
canvas.addEventListener('wheel', e => { e.preventDefault(); if (move) return; guided = false; zoomAbout(ex(e), ey(e), Math.exp(e.deltaY * 0.0015)); }, { passive: false });
let tapStart = null;
canvas.addEventListener('pointerdown', e => { canvas.setPointerCapture(e.pointerId); pointers.set(e.pointerId, [ex(e), ey(e)]); gesture = null;
  tapStart = pointers.size === 1 ? { x: ex(e), y: ey(e), t: performance.now() } : null; });
canvas.addEventListener('pointerup', e => { pointers.delete(e.pointerId); gesture = null;
  if (tapStart && performance.now() - tapStart.t < 400 && Math.hypot(ex(e) - tapStart.x, ey(e) - tapStart.y) < 6) tapAt(ex(e), ey(e));
  tapStart = null; });
canvas.addEventListener('pointercancel', e => { pointers.delete(e.pointerId); gesture = null; });
canvas.addEventListener('pointermove', e => {
  if (!pointers.has(e.pointerId) || move) return;
  const prev = pointers.get(e.pointerId);
  pointers.set(e.pointerId, [ex(e), ey(e)]);
  guided = false;
  if (pointers.size === 1) {
    const dx = ex(e) - prev[0], dy = ey(e) - prev[1];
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
addEventListener('keydown', e => { if (e.key === 'ArrowRight') next(); else if (e.key === 'ArrowLeft') back(); });

// ---------- settings panel ----------
function initSettings() {
  const $ = id => document.getElementById(id), panel = $('settings');
  $('gear').onclick = () => { panel.style.display = panel.style.display === 'block' ? 'none' : 'block'; };
  const check = (id, key, apply) => { const el = $(id); el.checked = settings[key];
    el.onchange = () => { settings[key] = el.checked; saveSettings(); apply(); }; apply(); };
  const pick = (id, key, apply) => { const el = $(id); el.value = String(settings[key]);
    el.onchange = () => { settings[key] = Number(el.value); saveSettings(); apply(); }; apply(); };
  check('setSound', 'sound', () => { if (!settings.sound) { stopAudio(); stopOver(); } else if (scene) applyAudioRule(current); });
  check('setFrame', 'frame', () => { maskOn = settings.frame; });
  check('setLandscape', 'landscape', () => {});
  check('setAhead', 'ahead', () => {});
  check('setStats', 'stats', () => { hud.style.display = settings.stats ? 'block' : 'none'; });
  pick('setDetail', 'detail', () => {});
  pick('setMemory', 'memory', () => { MAX_TILES = Math.round(BASE_TILES * settings.memory); });
}

// ---------- install (an icon on the home screen) ----------
const STANDALONE = matchMedia('(display-mode: standalone), (display-mode: fullscreen)').matches || navigator.standalone === true;
function showHint(text) { const h = document.getElementById('installHint'); h.textContent = text; h.style.display = 'block'; }
{
  const row = document.getElementById('installRow'), btn = document.getElementById('installBtn');
  let offer = null;
  // Chrome, Edge, Samsung Internet: the browser hands over an install prompt we can show.
  addEventListener('beforeinstallprompt', e => { e.preventDefault(); offer = e; row.style.display = 'flex'; });
  addEventListener('appinstalled', () => { row.style.display = 'none'; showHint('Added. Look for the icon on your home screen.'); });
  // Safari on iPhone / iPad has no such prompt; the reader does it from the Share menu.
  const ios = /iPhone|iPad|iPod/i.test(navigator.userAgent) || (navigator.platform === 'MacIntel' && navigator.maxTouchPoints > 1);
  if (ios && !STANDALONE) row.style.display = 'flex';
  btn.onclick = async () => {
    if (offer) { offer.prompt(); await offer.userChoice; offer = null; row.style.display = 'none'; }
    else showHint('Tap the Share button in Safari, then "Add to Home Screen".');
  };
}

// ---------- offline (sw.js keeps what has been seen; this fetches the rest) ----------
// Only on https or localhost, and only when the export shipped a service worker.
if ('serviceWorker' in navigator && BASE === '.' && (location.protocol === 'https:' || location.hostname === 'localhost' || location.hostname === '127.0.0.1')) {
  navigator.serviceWorker.register('sw.js').then(() => {
    const row = document.getElementById('offlineRow'), btn = document.getElementById('offlineBtn'), state = document.getElementById('offlineState');
    row.style.display = 'flex';
    btn.onclick = async () => {
      btn.disabled = true;
      try {
        const list = await (await fetch('files.json')).json();
        const total = list.reduce((a, f) => a + f.size, 0);
        let done = 0, next = 0, failed = 0;
        const worker = async () => {
          while (next < list.length) {
            const f = list[next++];
            try { const r = await fetch(f.path + VER); if (!r.ok) failed++; else await r.arrayBuffer(); } catch { failed++; }
            done += f.size;
            state.textContent = Math.round(done / total * 100) + '%';
          }
        };
        await Promise.all([1, 2, 3, 4].map(worker));
        state.textContent = failed ? failed + ' file(s) failed' : 'Saved (' + Math.round(total / 1048576) + ' MB)';
        // Saved means kept inside the browser: nothing appears among the phone's files or apps.
        if (!failed) showHint(STANDALONE ? 'This now opens without internet.'
          : 'This page now opens without internet at the same address. For an icon, add it to your home screen.');
      } catch { state.textContent = 'Could not save'; }
      btn.disabled = false;
    };
  }).catch(() => {});
}

// ---------- audio (AUDIO.md: one rule, applied on every arrival) ----------
const clips = new Map();     // file -> HTMLAudioElement
let playing = null, blockedClip = null;
function stopAudio() { if (playing) { playing.pause(); playing = null; } blockedClip = null; }
// The waypoint whose audio rule applies at i: i itself if it has a clip or "stop
// audio", else whatever applies at the source of its first incoming edge.
function resolveAudio(i, guard = 32) {
  for (; guard > 0 && i >= 0; guard--) {
    const n = scene.waypoints[i];
    if (n.audio || n.stopAudio) return i;
    const e = scene.edges.find(e => e.to === i);
    i = e ? e.from : -1;
  }
  return -1;
}
function startClip(a) {
  a.currentTime = 0;
  const p = a.play();
  // Browsers refuse sound before the reader has touched the page: try again then.
  if (p) p.catch(() => { if (playing === a) blockedClip = a; });
}
function applyAudioRule(i) {
  stopAudio();
  if (!settings.sound) return;
  const r = resolveAudio(i), n = r >= 0 ? scene.waypoints[r] : null;
  if (!n || !n.audio) return;
  const a = clipFor(n.audio);
  a.loop = !!n.audioLoops;
  playing = a; startClip(a);
}
// An event's own sound: "stop" silences the background sound first; a looping
// sound becomes the background sound, any other plays once over it.
const overClips = new Set();
function clipFor(file) {
  let a = clips.get(file);
  if (!a) { a = new Audio(U('fx/' + file)); clips.set(file, a); }
  return a;
}
function stopOver() { for (const a of overClips) a.pause(); overClips.clear(); }
function eventSound(id) {
  const e = (scene.events || []).find(e => e.id === id);
  if (!e || !(e.audio || e.stopAudio)) return;
  if (e.stopAudio) stopAudio();
  if (!e.audio || !settings.sound) return;
  if (e.audioLoops) { stopAudio(); const a = clipFor(e.audio); a.loop = true; playing = a; startClip(a); return; }
  const a = clipFor(e.audio).cloneNode();        // its own element, so the same sound can overlap itself
  overClips.add(a);
  a.addEventListener('ended', () => overClips.delete(a));
  const p = a.play(); if (p) p.catch(() => overClips.delete(a));
}
for (const ev of ['pointerdown', 'keydown'])
  addEventListener(ev, () => { if (blockedClip && blockedClip === playing) { const a = blockedClip; blockedClip = null; startClip(a); } }, true);

// ---------- navigation overlay (port of render_reader_branch_overlay) ----------
// Back button bottom-left while there is history; one button per way forward,
// in a centred bottom row or, when the artist placed it, at its own position.
// A button wears the skin, size and position of the next STOP it leads to.
// Sizes: the app uses 140 px buttons in its own window; here they are scaled to
// the artist's frame, taking that window as UI_REF_WIDTH px wide.
const UI_REF_WIDTH = 1440, BUTTON_SIDE = 140, OVERLAY_PAD = 12;
const overlayEl = document.getElementById('overlay'), rowEl = document.getElementById('row');
let overlayKey = '';
function skinSource(target) {
  let i = target;
  for (let guard = 32; guard > 0 && scene.waypoints[i].transition; guard--) {
    const t = firstEdgeFrom(i);
    if (t < 0) return target;
    i = t;
  }
  return scene.waypoints[i].transition ? target : i;
}
function navigateTo(i) { if (!scene.waypoints[current].transition) history.push(current); goTo(i); }
function updateOverlay() {
  const framed = guided && maskOn;
  const fw = framed ? Math.min(winW, winH * aspect) : winW, fh = framed ? fw / aspect : winH;
  const fx = (winW - fw) / 2, fy = (winH - fh) / 2;
  const key = [current, history.length > 0, Math.round(fw), Math.round(fh), winW, winH].join();
  if (key === overlayKey) return;
  overlayKey = key;
  for (const el of [...overlayEl.children]) if (el !== rowEl) el.remove();
  rowEl.replaceChildren();
  const here = scene.waypoints[current];
  if (!here || here.transition) return;                  // auto-advancing: nothing to choose, no way back
  const u = fw / UI_REF_WIDTH, pad = OVERLAY_PAD * u;
  if (history.length) {
    const b = document.createElement('button'), side = Math.max(40, BUTTON_SIDE * 0.6 * u);
    b.id = 'backBtn'; b.setAttribute('aria-label', 'Back');
    b.innerHTML = '<svg viewBox="0 0 24 24"><path fill="currentColor" d="M10.83 12l4.95 4.95-1.42 1.41L8 12l6.36-6.36 1.42 1.41z"/></svg>';
    b.style.width = b.style.height = side + 'px';
    b.style.left = fx + 2 * pad + 'px'; b.style.top = fy + fh - 2 * pad - side + 'px';
    b.onclick = back;
    overlayEl.appendChild(b);
  }
  rowEl.style.left = fx + fw / 2 + 'px'; rowEl.style.bottom = winH - (fy + fh) + 2 * pad + 'px'; rowEl.style.gap = pad + 'px';
  for (const e of scene.edges) {
    if (e.from !== current) continue;
    const src = scene.waypoints[skinSource(e.to)];
    const side = Math.max(44, BUTTON_SIDE * u * (src.buttonScale || 1));
    const b = document.createElement('button');
    b.className = 'choice'; b.style.width = b.style.height = side + 'px';
    if (src.skin) {
      const img = new Image(); img.src = U('skins/' + src.skin); img.alt = e.label || src.label || 'Continue'; img.draggable = false;
      b.appendChild(img);
    } else {
      b.classList.add('plain');
      b.textContent = e.label || src.label || '(unnamed)';
    }
    b.onclick = () => navigateTo(e.to);
    if (src.buttonPosCustom) {
      b.classList.add('float');
      b.style.left = fx + src.buttonPos[0] * fw + 'px'; b.style.top = fy + src.buttonPos[1] * fh + 'px';
      overlayEl.appendChild(b);
    } else rowEl.appendChild(b);
  }
}

// ---------- frame loop ----------
// "Always landscape": on an upright screen the whole stage is turned a quarter,
// so it works everywhere (browsers only allow locking the orientation in full screen).
let turned = false, stageW = 0, stageH = 0;
const stage = document.getElementById('stage');
function orient() {
  const iw = innerWidth, ih = innerHeight, turn = !!settings.landscape && ih > iw;
  const w = turn ? ih : iw, h = turn ? iw : ih;
  if (turn === turned && w === stageW && h === stageH) return;
  turned = turn; stageW = w; stageH = h;
  stage.style.width = w + 'px'; stage.style.height = h + 'px';
  stage.style.transform = turn ? 'rotate(90deg) translateY(-100%)' : '';
}
function resize() {
  orient();
  dpr = Math.min(window.devicePixelRatio || 1, 2);
  const oldW = winW, oldH = winH;
  winW = canvas.clientWidth; winH = canvas.clientHeight;
  // The window changed shape (phone turned, landscape switched, window resized):
  // a guided view is fitted to the window, so fit it again.
  if ((winW !== oldW || winH !== oldH) && scene && scene.waypoints.length && guided && (move || current >= 0) && frameNo > 0) {
    const T = waypointTarget(scene.waypoints[current]);
    if (move) move.T = T; else setCamAbout(T.cx, T.cy, T.s, T.r);
  }
  const w = Math.round(winW * dpr), h = Math.round(winH * dpr);
  if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
}
let last = performance.now(), acc = 0, accN = 0, worst = 0, hudText = '';
function frame(now) {
  const dt = Math.min(0.1, (now - last) / 1000); last = now;
  frameNo++;
  resize();
  tickMove(dt); tickEvents(dt); tickFrame(); tickFlipbooks(dt); tickFxGroups(dt); tickRuntime(dt);
  stats.draws = stats.tris = stats.tilesDrawn = stats.culled = stats.fallback = stats.waiting = stats.groups = 0;
  curProg = null;
  gl.viewport(0, 0, canvas.width, canvas.height);
  const bg = scene.background;
  gl.clearColor(bg[0], bg[1], bg[2], 1); gl.clear(gl.COLOR_BUFFER_BIT);
  gl.enable(gl.BLEND); gl.blendFunc(gl.ONE, gl.ONE_MINUS_SRC_ALPHA);     // premultiplied
  gl.activeTexture(gl.TEXTURE0);
  const t0 = performance.now();
  for (let i = 0; i < items.length; i++) {
    if (items[i].g === 'begin') { if (groupVisible(i)) beginGroup(); else i = groupEnd(i); continue; }
    if (items[i].g === 'end') { endGroup(items[i].begin); continue; }
    if (items[i].c.t !== 'fx') { drawItem(items[i]); continue; }
    let j = i;
    while (j + 1 < items.length && items[j + 1].c.t === 'fx' && items[j + 1].layer === items[i].layer) j++;
    drawFxRun(i, j); i = j;
  }
  const cpu = performance.now() - t0;
  if (settings.ahead && frameNo % 8 === 0 && scene.waypoints.length && readyCount < MAX_TILES * 0.7) {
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
  updateMask(); updateOverlay();
  // Keep the opening view covered until its tiles and meshes have arrived.
  if (coverEl && (stats.waiting === 0 || now - startTime > 10000)) {
    if (++quietFrames > 3) { coverEl.remove(); coverEl = null; }
  } else quietFrames = 0;
  acc += dt; accN++; worst = Math.max(worst, dt);
  if (acc >= 0.5) {
    let ready = 0; for (const e of tex.values()) if (e.state === 'ready') ready++;
    hudText =
      `fps ${(accN / acc).toFixed(0)}  worst ${(worst * 1000).toFixed(0)} ms  cpu-submit ${cpu.toFixed(1)} ms\n` +
      `draws ${stats.draws}  tiles ${stats.tilesDrawn}  tris ${Math.round(stats.tris).toLocaleString()}  culled ${stats.culled}/${items.length}  groups ${stats.groups}\n` +
      `textures ${ready} (${(gpuBytes / 1048576).toFixed(0)} MB)  queue ${queue.length}+${loading}  stand-ins ${stats.fallback}  waiting ${stats.waiting}\n` +
      `meshes ${(meshBytes / 1048576).toFixed(1)} MB (${Math.round(meshTrisLoaded).toLocaleString()} tris)` +
      (tessStats.strokes ? `  built from ${(tessStats.bytes / 1048576).toFixed(2)} MB of points in ${tessStats.ms.toFixed(0)} ms` : '') + `\n` +
      `runtime ${rtState}  rigs ${dynItems.filter(i => i.c.t === 'rig' && i.c.rt && i.c.rt.state === 'ready').length}` +
      `  effects ${dynItems.filter(i => i.c.t === 'fx' && i.c.rt && i.c.rt.state === 'ready').length}` +
      `  particles ${rtStats.particles}  sim ${rtStats.ms.toFixed(2)} ms\n` +
      `waypoint ${current}/${scene.waypoints.length - 1}  anchor ${frameA}/${anchors.length - 1}  log2 zoom ${(anchors[frameA].e - anchors[0].e - Math.log2(cam.s)).toFixed(2)}  ${winW}x${winH}@${dpr}`;
    hud.textContent = hudText; acc = 0; accN = 0; worst = 0;
  }
  requestAnimationFrame(frame);
}

fetch(U('scene.json')).then(r => r.json()).then(s => {
  scene = s;
  // The artist's choice at export is the default until the reader changes it.
  // Needed before the first resize(): the opening view is fitted to the window.
  if (settings.landscape === undefined) settings.landscape = scene.orientation === 'landscape';
  resize();
  loadAnchors();
  initSettings();
  prep(scene.root, { alpha: 1, parallax: null });
  for (const b of frameBoxes) b.src = b.bb.slice();      // boxes were gathered in the starting frame
  if (scene.waypoints.length) { goTo(0, true); tickMove(0); }
  else Object.assign(cam, { x: scene.home.x, y: scene.home.y, s: scene.home.s, r: scene.home.r });
  requestAnimationFrame(frame);
}).catch(err => { hud.style.display = 'block'; hud.textContent = 'failed to load scene: ' + err; });
