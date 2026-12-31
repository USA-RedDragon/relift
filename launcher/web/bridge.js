// The page side of the build Worker: reuse one tool session up to the end of a build.
// relift_exec(args, cwd, files, done): run relift.wasm over `files` ([[path, Uint8Array]]) and
// call done({code, stdout, stderr, error, written: [[path, Uint8Array]]}).
const { read_pad, forwardPad, forwardRawPad, forwardSecondaryPad, padRumble } = await import(new URL('pads.js', document.baseURI).href);
const { shared, once } = await import(new URL('shared.js', document.baseURI).href);
const S = shared();
const { EventRing, encode, KIND, pointerMessage, deviceMessage, viewMessage, keyMessage, keyLockFlags } = await import(new URL('events.js', document.baseURI).href);
const { engine, installTestHook } = await import(new URL('audio.js', document.baseURI).href);
const { openNoticeLink } = await import(new URL('notice-link.js', document.baseURI).href);

// Hand control back to the page between chunks, not just to the microtask queue.
export function relift_pick_yield() {
  return globalThis.scheduler?.yield?.() ?? new Promise(resolve => setTimeout(resolve, 0));
}

// Share a dedicated reader across picks. Never key by filename or replay a
// prefix. A request owns its File handle only until the transfer finishes.
let sliceSession;
function sliceReader(file) {
  if (typeof Worker !== 'function' || !(file instanceof File)) return;
  // A retry can arrive before the next sweep, even on a dead worker.
  sliceSession?.sweep();
  if (sliceSession) return sliceSession.read;
  let worker;
  try {
    worker = new Worker(new URL('slice-worker.js', document.baseURI), { type: 'module' });
  } catch { return; }
  const pending = new Map();
  let serial = 0;
  let watch;
  function remove(id) {
    pending.delete(id);
    if (!pending.size) clearInterval(watch);
  }
  // A lost reply would otherwise pin the pick's Wasm reservation after Back.
  // Check ownership, not elapsed time: even a very slow pick can still be live.
  function sweep() {
    for (const [id, request] of pending) {
      if (request.current()) continue;
      remove(id);
      request.reject(new Error('Incomplete file read'));
      if (!pending.size) stop();
    }
  }
  const stop = () => {
    if (sliceSession?.read !== read) return;
    sliceSession = undefined;
    if (pending.size) clearInterval(watch);
    worker.terminate();
    for (const { reject } of pending.values()) reject(new Error('File worker failed'));
    pending.clear();
  };
  worker.onerror = stop;
  // Chromium can dispatch messageerror without exposing an onmessageerror setter.
  worker.addEventListener('messageerror', stop);
  worker.onmessage = ({ data: { id, bytes, error, fatal } }) => {
    if (fatal) return stop();
    const request = pending.get(id);
    if (!request) return;
    remove(id);
    if (error || !(bytes instanceof ArrayBuffer)) request.reject(new Error(error || 'Invalid file data'));
    else request.resolve(bytes);
  };
  function read(file, start, end, current) {
    return new Promise((resolve, reject) => {
      if (sliceSession?.read !== read) throw new Error('File worker closed');
      const id = ++serial;
      if (!pending.size) watch = setInterval(sweep, 250);
      pending.set(id, { resolve, reject, current });
      try { worker.postMessage({ id, file, start, end }); }
      catch (error) { remove(id); reject(error); }
    });
  }
  sliceSession = { read, sweep };
  return read;
}

// The sink copies each view into the reserved Wasm buffer before read() can
// detach it again. A new Blob read per slice is expensive on Chromium.
export async function relift_pick_read(file, write, current = () => true) {
  const cap = 1024 * 1024;
  let remaining = file.size;
  if (!remaining) return;
  let reader;
  try {
    reader = file.stream().getReader({ mode: 'byob' });
  } catch (error) {
    // Hosts without Blob.stream or a byte stream can still read slices.
    // Never restart a failed read after handing bytes to the sink.
    if (!(error instanceof TypeError) && error.name !== 'NotSupportedError') throw error;
    const read = sliceReader(file);
    for (let start = 0; start < file.size; start += cap) {
      if (!current()) throw new Error('Incomplete file read');
      const end = Math.min(start + cap, file.size);
      const chunk = new Uint8Array(await (read ? read(file, start, end, current) : file.slice(start, end).arrayBuffer()));
      if (chunk.length !== end - start || !current() || !write(chunk)) throw new Error('Incomplete file read');
    }
    return;
  }
  try {
    let buffer = new ArrayBuffer(Math.min(cap, remaining));
    while (remaining) {
      const length = Math.min(cap, remaining);
      const view = new Uint8Array(buffer, 0, length);
      const { value, done } = await reader.read(view, { min: length });
      if (done || !value.byteLength || value.byteLength > length || !current() || !write(value)) {
        throw new Error('Incomplete file read');
      }
      remaining -= value.byteLength;
      buffer = value.buffer;
      if (remaining) {
        await relift_pick_yield();
        // A replacement can arrive after the sink accepted the previous chunk.
        if (!current()) throw new Error('Incomplete file read');
      }
    }
  } finally {
    if (remaining) {
      try { await reader.cancel(); } catch { /* preserve the read error */ }
    }
    reader.releaseLock();
  }
}

let tools;
const queued = [];
let next = 1;
const IDLE_MS = 120_000;
const NO_PROGRESS = 'The browser build stopped making progress.';
const WORKER_FAILED = 'The browser could not run the build tools.';
const isCompilerDigest = (value) => typeof value === 'string' && value.length === 64 && /^[0-9a-f]{64}$/.test(value);

/** Read the live compiler digest or this page's packaged digest without starting tools. */
export async function compilerIdentity() {
  if (tools?.compilerSha256 && !tools.retiring) return tools.compilerSha256;
  const stamped = window.RELIFT_PACKS?.compilerSha256;
  return isCompilerDigest(stamped) ? stamped : '';
}

function retire(session) {
  session.retiring = true;
  if (session.closed || session.waiting.size !== 0) return;
  session.closed = true;
  // The Worker API terminates immediately; there is no asynchronous exit event.
  session.worker.terminate();
  tools = undefined;
  while (queued.length && !tools?.retiring) dispatch(...queued.shift());
}

const isStopping = (call) => call.build && Atomics.load(call.ctl, 3) !== 0;

function fail(session, error) {
  if (session.closed) return;
  const pending = [...session.waiting.values()];
  session.waiting.clear();
  for (const call of pending) clearTimeout(call.timer);
  retire(session);
  for (const call of pending) call.done(isStopping(call) ? { cancelled: true } : { error });
}

function arm(session, id, call) {
  clearTimeout(call.timer);
  if (call.ctl && Atomics.load(call.ctl, 2)) return;
  call.timer = setTimeout(() => {
    if (!session.waiting.delete(id)) return;
    const cancelled = isStopping(call);
    if (call.build) Atomics.store(call.ctl, 3, 1);
    if (call.build || session.waiting.size === 0) retire(session);
    call.done(cancelled ? { cancelled: true } : { error: NO_PROGRESS });
  }, IDLE_MS);
}

function start() {
  if (tools) return tools;
  const worker = new Worker(new URL('worker.js', document.baseURI), { type: 'module' });
  const waiting = new Map();
  const session = { worker, waiting, retiring: false, closed: false };
  worker.onerror = (event) => {
    console.error('build worker failed', event.error?.stack ?? event.message);
    fail(session, WORKER_FAILED);
  };
  worker.onmessageerror = () => fail(session, WORKER_FAILED);
  worker.onmessage = ({ data }) => {
    if (data.id === undefined && isCompilerDigest(data.compilerSha256)) {
      session.compilerSha256 = data.compilerSha256;
      return;
    }
    const call = waiting.get(data.id);
    if (!call) return;
    if (data.done || data.error || data.cancelled) {
      waiting.delete(data.id);
      clearTimeout(call.timer);
      // Stop can race with a result already posted by the Worker.
      const cancelled = call.build && (data.cancelled || isStopping(call));
      if (!cancelled && data.stack) {
        if (call.log) call.log(data.stack);
        else console.error('build worker failed', data.stack);
      }
      // Cancellation and success let the original CLI calls drain. Only an
      // ordinary build failure disposes of the whole worker immediately.
      if (call.build && data.error && !cancelled) fail(session, WORKER_FAILED);
      else if (call.build || session.retiring) retire(session);
      call.done(cancelled ? { cancelled: true } : data);
      return;
    }
    if (data.progress && !isStopping(call)) arm(session, data.id, call);
    if (data.log && call.log) call.log(data.log);
  };
  return tools = session;
}

function dispatch(request, message, call) {
  const { id } = request;
  let session;
  try {
    session = request.session = start();
    session.waiting.set(id, call);
    session.worker.postMessage({ id, ...message, packs: window.RELIFT_PACKS });
    arm(session, id, call);
  } catch (error) {
    session?.waiting.delete(id);
    if (session && (call.build || session.waiting.size === 0)) retire(session);
    console.error('build worker failed', error);
    call.done({ error: WORKER_FAILED });
  }
}

function submit(message, call) {
  const request = { id: next++, ctl: call.ctl, session: undefined };
  if (tools?.retiring) queued.push([request, message, call]);
  else dispatch(request, message, call);
  return request;
}

export function relift_exec(args, cwd, files, done) {
  submit({ op: 'cli', args, cwd, files }, {
    done: (m) => done(m.error ? { error: m.error, written: [] } : m.done),
  });
}

// Get the files declared by the component's own pack; don't download the component itself.
export function relift_component_notices(component, done, guest) {
  const packs = window.RELIFT_PACKS;
  import(new URL('notices.js', document.baseURI).href)
    .then(({ readComponentNotices }) => readComponentNotices(component, packs, guest))
    .then(done, () => done(undefined));
}

/** Load the same projectFiles entries as local import. No local originals enter Git. */
export async function relift_git_project(url) {
  const { fetchGitProject } = await import(new URL('git.js', document.baseURI).href);
  const { commit, files } = await fetchGitProject(url);
  return { commit, projectFiles: files };
}

/** Build a program in the Worker; `on` gets {log}, {done, notices, compilerSha256}, {cancelled} or {error, errorKind?}.
 * Optional projectFiles: [{path: string relative to /w, bytes: Uint8Array}], including relift.toml.
 * originals maps slots to staged project-relative names, never to picker paths.
 */
let n64Build;
const N64_TRANSFER_PAGE = 15, N64_TRANSFER_LABEL = 16;

async function n64ProgramKey(bytes) {
  if (!crypto.subtle) return;
  const digest = await crypto.subtle.digest('SHA-256', bytes);
  return Array.from(new Uint8Array(digest), b => b.toString(16).padStart(2, '0')).join('');
}

function n64BuildVariant(input) {
  return new Promise((resolve, reject) => {
    const sab = new SharedArrayBuffer(16);
    submit({ ...input, sab, n64TransferPak: true }, {
      build: true, ctl: new Int32Array(sab),
      done: message => {
        if (message.done?.n64TransferPak === true) {
          resolve({ program: message.done.program, notices: message.done.notices });
        } else reject(new Error(message.error || WORKER_FAILED));
      },
    });
  });
}

export function relift_build(name, bytes, on, jobs, projectFiles, projectGuest, originals, projectKind = 'game', manual = false) {
  // An explicit selection replaces the raw source; never merge in other page files.
  const input = projectFiles === undefined ? { rom: { name, bytes, ...(manual ? { manual } : {}) } } : { projectFiles, originals, projectKind };
  const sab = new SharedArrayBuffer(16);
  const ctl = new Int32Array(sab);
  const request = { op: 'build', ...input, projectGuest, ...(jobs ? { jobs } : {}) };
  const canTransfer = window.RELIFT_PACKS?.n64TransferPak && projectKind === 'game' &&
    (projectGuest === 'n64' || (!manual && projectFiles === undefined && /\.(?:z64|v64|n64)$/i.test(name)));
  return submit({ ...request, sab }, {
    build: true,
    ctl,
    log: (line) => on({ log: line }),
    done: (m) => {
      if (m.cancelled) on({ cancelled: true });
      else if (m.error) on({ error: m.error, ...(m.errorKind ? { errorKind: m.errorKind } : {}) });
      else {
        if (canTransfer) n64Build = { input: request, key: n64ProgramKey(m.done.program) };
        on({
          done: m.done.program,
          ...(m.done.notices ? { notices: m.done.notices } : {}),
          ...(m.done.compilerSha256 ? { compilerSha256: m.done.compilerSha256 } : {}),
        });
      }
    },
  });
}

function finishRun(run) {
  if (run.finished) return;
  run.finished = true;
  run.motors?.forEach(motor => motor?.stop());
  run.n64Picker?.remove();
  run.n64Picker = null;
  run.launch = null;
  clearTimeout(run.stopTimer);
  run.worker.terminate();
  if (S.stopping === run) {
    S.stopping = null;
    S.run?.launch?.();
  }
}

export function relift_run(program, files) {
  const sab = new SharedArrayBuffer(24);
  const ctl = new Int32Array(sab);
  const events = new EventRing(new SharedArrayBuffer(EventRing.bytes(256)));
  const run = { sab, ctl, events, frame: undefined, overlays: [], picture: null, area: null, scale: 1, worker: new Worker(new URL('run-worker.js', document.baseURI), { type: 'module' }) };
  const runtimePack = window.RELIFT_PACKS?.n64TransferPak;
  let transferContext, transfer, selected, prepare;
  const transferLoadFailures = new Set();
  run.motors = Array.from({ length: 4 }, (_, player) => padRumble(() => {
    if (S.run !== run || S.blurred || document.hidden) return;
    const pads = Array.from(navigator.getGamepads?.() ?? []).filter(pad => pad?.connected);
    const assigned = player === 0 ? run.padIndex : player === 1 ? run.secondaryPadIndex : undefined;
    return assigned === undefined ? pads[player] : pads.find(pad => pad.index === assigned);
  }));
  run.worker.onerror = () => finishRun(run);
  run.worker.onmessage = ({ data }) => {
    if (run.finished) return;
    if (data.video) run.frame = { w: data.w, h: data.h, rgb: new Uint8Array(data.video) };
    if (data.overlay) { run.overlays.push(data.overlay); run.seen = { count: (run.seen?.count || 0) + 1, last: { w: data.overlay.width, h: data.overlay.height, x: data.overlay.x, y: data.overlay.y, rw: data.overlay.w, rh: data.overlay.h, bytes: data.overlay.rgba?.length } }; }
    if (data.picture) run.picture = data.picture.w ? data.picture : null;
    if (S.run === run && data.rumble) {
      const [player, low, high] = data.rumble;
      if (run.motors[player]?.set(low, high) === 'no device') console.debug('relift rumble: no device', player);
    }
    if (typeof data.relativeMouse === 'boolean' && run.relativeMouse !== data.relativeMouse) {
      if (S.run === run) cancelContacts();
      run.relativeMouse = data.relativeMouse;
    }
    if (data.controlsScheme) { run.controlsScheme = true; sendMenuScheme(run); }
    if (data.eventsDrained) flushMouse(run);
    if (S.run === run && data.openURL) openNoticeLink(data.openURL);
    if (S.run === run && transfer && Number.isInteger(data.transferPort) && data.transferPort >= 0 && data.transferPort < 4 && !run.n64Picker) {
      const dismiss = () => {
        run.n64Picker?.remove();
        run.n64Picker = null;
        document.querySelector('canvas')?.focus();
      };
      const navigate = page => {
        run.events.push(encode(N64_TRANSFER_PAGE, page));
        dismiss();
      };
      const port = data.transferPort;
      run.n64Picker = transfer.makeTransferPicker(transferContext.saveKey, selected, port, transferLoadFailures.has(port), () => {
        for (const code of ['F1', 'F12']) {
          run.events.push(keyMessage({ code }, true, 0));
          run.events.push(keyMessage({ code }, false, 0));
        }
        dismiss();
      }, prepare, navigate, (port, file) => {
        transferLoadFailures.delete(port);
        updateTransferRow(port, file);
      });
    }
    if (data.error) console.error('program failed', data.error);
    if (data.playBlocked) run.startError = data.playBlocked;
    /** Terminal replies follow any pending /data write. */
    if ('exit' in data || 'error' in data || 'playBlocked' in data) finishRun(run);
  };
  const bytes = new Uint8Array(program);
  // Copy wasm-backed inputs now, but don't let a restart read /data until the old worker drains.
  const message = { bytes, sab, ring: engine.ring.sab, events: events.data.buffer, files: files.map(([n, b]) => [n, new Uint8Array(b)]) };
  function updateTransferRow(port, file) {
    const text = new Uint8Array(143);
    const { written } = new TextEncoder().encodeInto(`Transfer Pak · ${file?.name ?? 'No cartridge chosen'}`, text);
    for (let at = 0; at < written; at += 12) {
      const bytes = text.subarray(at, at + 12);
      const event = encode(N64_TRANSFER_LABEL);
      event.set([port, at, bytes.length], 9);
      event.set(bytes, 12);
      run.events.push(event);
    }
  }
  run.launch = async () => {
    run.launch = null;
    try {
      if (runtimePack) {
        try {
          const { dataScope } = await import(new URL('data.js', document.baseURI).href);
          const module = await WebAssembly.compile(bytes);
          const scope = await dataScope(module, bytes);
          if (scope.root?.startsWith('relift_save_v1_n64_')) {
            const key = await n64ProgramKey(bytes);
            if (key) {
              const cache = [new URL(runtimePack, document.baseURI).href, key];
              const picker = await import(new URL('n64-transfer-picker.js', document.baseURI).href);
              const cached = await picker.hasTransferProgram(cache);
              const source = n64Build;
              if (cached || (source && await source.key === key)) {
                let variant;
                transferContext = { guest: 'n64', saveKey: scope.root, optionalProgram: async () => {
                  if (cached && !variant) variant = await picker.transferProgram(cache);
                  if (!variant) {
                    if (!source || await source.key !== key) throw new Error(WORKER_FAILED);
                    variant = await n64BuildVariant(source.input);
                    await picker.rememberTransferProgram(cache, variant);
                    if (n64Build === source) n64Build = undefined;
                  }
                  return variant;
                } };
              }
            }
          }
        } catch (error) { console.error('Transfer Pak storage', error); }
      }
      if (runtimePack && transferContext?.guest === 'n64') {
        transfer = await import(new URL('n64-transfer-picker.js', document.baseURI).href);
        selected = (await transfer.transferCartridges(transferContext.saveKey)).map((result, port) => {
          if (result.status === 'fulfilled') return result.value;
          transferLoadFailures.add(port);
          console.error('Transfer Pak storage', result.reason);
        });
        message.transferPicker = true;
        run.controlsScheme = true;
        sendMenuScheme(run);
        selected.forEach((file, port) => { if (file) updateTransferRow(port, file); });
        let response;
        prepare = () => response ??= Promise.resolve().then(transferContext.optionalProgram).catch(error => {
          response = undefined;
          throw error;
        });
        if (selected.some(Boolean)) {
          try {
            const optional = await prepare();
            const cartridges = await Promise.allSettled(selected.map(async file => file && new Uint8Array(await file.arrayBuffer())));
            for (const [port, result] of cartridges.entries()) {
              if (result.status === 'rejected') {
                transferLoadFailures.add(port);
                console.error('Transfer Pak storage', result.reason);
              }
            }
            if (!transferLoadFailures.size) {
              const program = Uint8Array.from(optional.program ?? optional);
              const notices = optional.notices && new Uint8Array(optional.notices);
              message.bytes = program;
              message.transfer = cartridges.map(result => result.value);
              if (notices) {
                message.files = message.files.filter(([name]) => name !== 'licenses/runtime-NOTICES');
                message.files.push(['licenses/runtime-NOTICES', notices]);
              }
            }
          } catch (error) {
            selected.forEach((file, port) => { if (file) transferLoadFailures.add(port); });
            console.error('Transfer Pak storage', error);
          }
        }
      }
      if (run.finished || S.run !== run) return;
      engine.writer.flush();
      run.worker.postMessage(message, [message.bytes.buffer]);
    } catch (error) {
      run.startError = String(error);
      finishRun(run);
    }
  };
  S.run = run;
  if (!S.stopping) void run.launch();
  sendDevices(run);
  return run;
}

const pads = () => (navigator.getGamepads ? [...navigator.getGamepads()].filter(Boolean).length : 0);
function sendDevices(run) { run.events.push(deviceMessage(navigator.maxTouchPoints > 0, pads())); }

const menuScheme = globalThis.matchMedia?.('(prefers-color-scheme: dark)');
function sendMenuScheme(run) {
  if (!run.controlsScheme) return;
  const dark = menuScheme?.matches;
  if (dark !== undefined && run.menuDark !== dark && run.events.push(encode(KIND.theme, Number(dark))))
    run.menuDark = dark;
}

/** The area (CSS pixels, relative to the canvas) and scale the program draws and takes touches in. */
export function relift_run_view(run, x0, y0, x1, y1, scale) {
  const box = document.querySelector('canvas')?.getBoundingClientRect();
  run.area = { x: (box?.left || 0) + x0, y: (box?.top || 0) + y0, w: x1 - x0, h: y1 - y0 };
  run.scale = scale;
  run.events.push(viewMessage(run.area, scale));
  sendMenuScheme(run);
}
export function relift_run_overlay(run) { return run.overlays.shift(); }
export function relift_run_picture(run) { return run.picture; }

function flushMouse(run) {
  const queue = run.mouseQueue;
  if (!queue?.length) return;
  if (run.ctl.length > 5) Atomics.store(run.ctl, 5, 1);
  let sent = 0;
  while (sent < queue.length && run.events.push(queue[sent])) sent++;
  queue.splice(0, sent);
  if (!queue.length && run.ctl.length > 5) Atomics.store(run.ctl, 5, 0);
}

function forwardMouse(run, message) {
  (run.mouseQueue ??= []).push(message);
  flushMouse(run);
}

function forward(e) {
  const run = S.run;
  if (!run || !run.area || document.hidden || run.n64Picker?.contains(e.target)) return;
  const contacts = run.contacts ??= new Map();
  const relative = run.relativeMouse && e.pointerType === 'mouse';
  const message = pointerMessage(e, run.area, run.scale, relative, relative && contacts.has(e.pointerId));
  if (!message) return;
  if (e.type === 'pointerdown') {
    contacts.set(e.pointerId, e.pointerType);
    if (relative) e.target?.setPointerCapture?.(e.pointerId);
    if (e.isPrimary && e.button === 0) run.primary = e.pointerId;
  } else if (e.type === 'pointermove') {
    // A held drag can resume after a tab switch without a new down. Keep mouse hover.
    if (!contacts.has(e.pointerId) && (e.pointerType !== 'mouse' || e.buttons)) return;
  } else {
    contacts.delete(e.pointerId);
    if (run.primary === e.pointerId) run.primary = undefined;
  }
  if (relative) {
    if (run.seen?.last?.w) {
      const absolute = pointerMessage(e, run.area, run.scale, false);
      if (absolute) run.events.push(absolute);
    }
    forwardMouse(run, message);
  } else run.events.push(message);
}

function cancelContacts() {
  const run = S.run;
  if (!run) return;
  for (const [id, type] of run.contacts ?? []) {
    if (type === 'mouse' && run.relativeMouse) forwardMouse(run, encode(KIND.mouse));
    else run.events.push(type === 'mouse' ? encode(KIND.pointer, 3) : encode(KIND.touch, (id << 2) | 3));
  }
  run.contacts?.clear();
  run.primary = undefined;
  // Hidden tabs may never repaint. Release the worker's packed stylus synchronously.
  relift_run_keys(run, Atomics.load(run.ctl, 1));
}
function requestSave() {
  const ctl = S.run?.ctl;
  if (!ctl || ctl.length < 5) return;
  Atomics.store(ctl, 4, 1);
  Atomics.add(ctl, 0, 1);
  Atomics.notify(ctl, 0);
}
function releasePad(run) {
  forwardRawPad(run, null);
  forwardPad(run, read_pad([]));
}
function releaseKeys(run) {
  for (const code of run.releasing ?? []) {
    if (!run.events.push(keyMessage({ code }, false, run.keyLocks))) return;
    run.releasing.delete(code);
  }
}
once('forward', () => {
  menuScheme?.addEventListener('change', () => { if (S.run) sendMenuScheme(S.run); });
  addEventListener('blur', () => {
    cancelContacts();
    S.blurred = true;
    const run = S.run;
    if (!run) return;
    releasePad(run);
    forwardSecondaryPad(run, null);
    for (const code of run.menuKeys ?? []) (run.releasing ??= new Set()).add(code);
    run.menuKeys?.clear();
    releaseKeys(run);
  });
  addEventListener('focus', () => { S.blurred = false; });
  addEventListener('visibilitychange', () => { if (document.hidden) { cancelContacts(); requestSave(); } });
  addEventListener('pagehide', requestSave);
  for (const type of ['pointerdown', 'pointermove', 'pointerup', 'pointercancel']) addEventListener(type, forward, true);
  addEventListener('lostpointercapture', e => {
    if (S.run?.relativeMouse && S.run.contacts?.has(e.pointerId)) cancelContacts();
  }, true);
  for (const [type, down] of [['keydown', true], ['keyup', false]]) {
    addEventListener(type, (e) => {
      if (!S.run || S.blurred || e.repeat || S.run.n64Picker?.contains(e.target)) return;
      S.run.keyLocks = keyLockFlags(e);
      const message = keyMessage(e, down, S.run.keyLocks);
      if (!message) return;
      releaseKeys(S.run);
      const held = S.run.menuKeys ??= new Set();
      if (S.run.events.push(message)) {
        if (down) held.add(e.code); else held.delete(e.code);
      } else if (!down && held.delete(e.code)) {
        (S.run.releasing ??= new Set()).add(e.code);
      }
    }, true);
  }
  addEventListener('wheel', (e) => {
    const run = S.run, area = run?.area;
    if (!area || run.n64Picker?.contains(e.target) || !run.seen?.last.w || !e.deltaY || e.clientX < area.x || e.clientX >= area.x + area.w ||
        e.clientY < area.y || e.clientY >= area.y + area.h) return;
    e.preventDefault();
    run.events.push(encode(KIND.wheel, Math.sign(e.deltaY) * 100));
  }, { capture: true, passive: false });
  addEventListener('gamepadconnected', () => S.run && sendDevices(S.run));
  addEventListener('gamepaddisconnected', (e) => {
    const run = S.run;
    if (!run) return;
    if (e.gamepad && run.padIndex === e.gamepad.index) releasePad(run);
    if (e.gamepad && run.secondaryPadIndex === e.gamepad.index) forwardSecondaryPad(run, null);
    sendDevices(run);
  });
});
export function relift_run_keys(run, mask) {
  sendMenuScheme(run);
  flushMouse(run);
  // egui can still report the old press after focus returns. Only a new primary
  // down arms the DS contact (bit 12 and the two high coordinate bytes).
  if (run.primary === undefined && (mask & 0x1000)) mask &= 0xefff;
  if (Atomics.load(run.ctl, 1) === (mask | 0)) return;
  Atomics.store(run.ctl, 1, mask);
  Atomics.add(run.ctl, 0, 1);
  Atomics.notify(run.ctl, 0);
}
/**
 * The single place the page's controller is read, once per call (the app calls it each frame while a program runs):
 * [button bits, left x, left y, right x, right y]. The host->guest pad and axes messages (kinds 6 and 7) are sent from here.
 */
export function relift_pad() {
  const pads = Array.from(navigator.getGamepads?.() ?? []);
  const state = read_pad(pads);
  if (S.run) {
    releaseKeys(S.run);
    const player = pads.find(p => p?.connected);
    S.run.padIndex = player?.index;
    if (S.blurred || player?.mapping !== 'standard') releasePad(S.run);
    else {
      forwardRawPad(S.run, player);
      forwardPad(S.run, state);
    }
    const secondary = pads.find(p => p?.connected && p.index !== player?.index && p.mapping === 'standard');
    S.run.secondaryPadIndex = secondary?.index;
    forwardSecondaryPad(S.run, S.blurred ? null : secondary);
  }
  return Float32Array.of(state.buttons, ...state.axes);
}
export function relift_run_frame(run) {
  const frame = run.frame;
  run.frame = undefined;
  return frame;
}
export function relift_run_start_error(run) {
  return run.startError;
}
export function relift_run_stop(run) {
  if (S.run === run) {
    S.run = null;
    document.getElementById('relift-notice-link')?.remove();
    run.n64Picker?.remove();
    run.n64Picker = null;
  }
  if (run.finished || Atomics.exchange(run.ctl, 2, 1)) return;
  if (run.launch) return finishRun(run); // Never started; no saves to drain.
  S.stopping = run;
  Atomics.add(run.ctl, 0, 1);
  Atomics.notify(run.ctl, 0);
  run.stopTimer = setTimeout(() => {
    // A stuck guest never reaches the worker's save drain (control word 3).
    if (!Atomics.load(run.ctl, 3)) return finishRun(run);
    run.stopTimer = setTimeout(() => {
      console.warn('Timed out waiting for program saves; changes may be lost.');
      finishRun(run);
    }, 30_000);
  }, 1000);
}

/** Drop the cached build tools (the site's OPFS "packs" folder); projects and saves are elsewhere. */
export async function relift_clear_cache() {
  const root = await navigator.storage.getDirectory();
  await root.removeEntry('packs', { recursive: true }).catch(() => {});
}

/** The worker sets the acknowledgement only while it is actually at a gate. */
export function relift_build_held({ ctl }) {
  const pause = Atomics.load(ctl, 2);
  return pause !== 0 && Atomics.load(ctl, 0) === pause;
}

/** Pause (hold at the next step) or stop a build in the Worker. */
export function relift_build_control({ ctl, session, id }, paused, stopped) {
  // Give every pause a new token; a late acknowledgement of a previous
  // hold must not turn a subsequent Pausing into Paused.
  const wasPaused = Atomics.exchange(ctl, 2, paused ? Atomics.add(ctl, 1, 1) + 1 : 0);
  if (stopped) {
    Atomics.store(ctl, 3, 1);
    const index = queued.findIndex(([request]) => request.id === id);
    if (index !== -1) {
      const [[, , call]] = queued.splice(index, 1);
      call.done({ cancelled: true });
      return;
    }
  }
  const call = session?.waiting.get(id);
  if (!call) return;
  if (stopped) {
    retire(session); // New requests must queue before the cancellation acknowledgement.
    arm(session, id, call);
  } else if (wasPaused && !paused) arm(session, id, call);
  else if (paused) clearTimeout(call.timer);
}

// --- durable project files in OPFS (folder "files"), mirrored from the app's in-memory files ---
async function filesDir(parts, create) {
  let dir = await (await navigator.storage.getDirectory()).getDirectoryHandle('files', { create: true });
  for (const part of parts) dir = await dir.getDirectoryHandle(part, { create });
  return dir;
}
// The page reads the library, but the wasm-bindgen copy publishes its files.
S.storageChain ??= Promise.resolve();
// Keep the queue usable after a failed batch, but return that batch's own rejection.
function enqueue(work) {
  const result = S.storageChain.then(work);
  S.storageChain = result.catch(() => {});
  return result;
}

/** Ordered [path, bytes or null for deletion] entries, receipt last. */
export function relift_store_commit(entries) {
  if (navigator.storage?.persist) once('project-persistence', () => {
    try { navigator.storage.persist().catch(() => {}); } catch { /* best effort */ }
  });
  return enqueue(async () => {
    for (const [path, bytes] of entries) {
      const parts = path.split('/').filter(Boolean);
      const name = parts.pop();
      if (bytes === null) {
        try {
          const dir = await filesDir(parts, false);
          await dir.removeEntry(name, { recursive: true });
        } catch (error) {
          if (error.name !== 'NotFoundError') throw error;
        }
        continue;
      }
      const dir = await filesDir(parts, true);
      const file = await dir.getFileHandle(name, { create: true });
      const writable = await file.createWritable();
      try {
        await writable.write(bytes);
        await writable.close();
      } catch (error) {
        await writable.abort().catch(() => {});
        throw error;
      }
    }
  });
}

export function relift_store_put(path, bytes) {
  relift_store_commit([[path, bytes.slice()]]).catch((e) => console.error('storage', e));
}
export function relift_store_delete(path) {
  relift_store_commit([[path, null]]).catch((e) => console.error('storage', e));
}
export async function relift_game_data(program) {
  const { exportData } = await import(new URL('data.js', document.baseURI).href);
  return exportData(program);
}

/** Restore project files and only the library generations selected by browser.json. */
export async function relift_store_load() {
  await S.storageChain;
  const out = [];
  const walk = async (dir, prefix) => {
    // OPFS enumeration order is unspecified. Defer only generation directories;
    // legacy builds store the executable and sidecars directly under build/.
    const generations = /^library\/[^/]+\/build\/$/.test(prefix) ? new Map() : null;
    let record;
    for await (const [name, handle] of dir.entries()) {
      if (handle.kind === 'directory') {
        if (generations && /^[a-f0-9]{64}$/.test(name)) generations.set(name, handle);
        else await walk(handle, prefix + name + '/');
      } else {
        const bytes = new Uint8Array(await (await handle.getFile()).arrayBuffer());
        out.push([prefix + name, bytes]);
        if (generations && name === 'browser.json') record = bytes;
      }
    }
    if (!generations?.size || !record) return;
    try {
      if (JSON.parse(new TextDecoder().decode(record))?.versioned !== true) return;
    } catch { return; } // A malformed receipt selects no generation.
    // Match web_library::read: hash the stored bytes, not reserialized JSON.
    const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', record));
    const id = Array.from(digest, (b) => b.toString(16).padStart(2, '0')).join('');
    if (generations.has(id)) await walk(generations.get(id), prefix + id + '/');
  };
  await walk(await filesDir([], true), '');
  window.RELIFT_STORED = out;
  return out.length;
}

/** Fill the screen with the game canvas (or leave fullscreen). */
function toggleFullscreen() {
  if (document.fullscreenElement) { document.exitFullscreen(); return; }
  document.querySelector('canvas')?.requestFullscreen?.({ navigationUI: 'hide' }).catch((e) => console.error('fullscreen', e));
}

// Firefox only honours requestFullscreen inside the input event itself, not a later animation frame,
// so while a program runs the F11 key is handled here, synchronously. The app's own request for the
// same key press (a frame later) is then skipped.
window.RELIFT_RUNNING ??= false;
once('f11', () => addEventListener('keydown', (e) => {
  if (window.RELIFT_RUNNING && e.code === 'F11' && !e.repeat && !e.ctrlKey && !e.metaKey && !e.altKey) {
    e.preventDefault();
    S.handledAt = performance.now();
    toggleFullscreen();
  }
}, true));

export function relift_toggle_fullscreen() {
  if (performance.now() - S.handledAt > 2000) toggleFullscreen();
}

export function relift_set_running(on) {
  window.RELIFT_RUNNING = on;
}

/** True when the page or the browser has the window filling the screen (F11 may be the browser's). */
export function relift_window_fullscreen() {
  return !!document.fullscreenElement || matchMedia('(display-mode: fullscreen)').matches;
}

// Taps that should enter fullscreen (the Run button, the game picture). A browser grants it only
// inside the tap itself, so the page watches taps on the rectangles the app publishes. Touch only:
// a mouse has F11.
export function relift_fullscreen_targets(flat) {
  S.targets = [];
  for (let i = 0; i + 3 < flat.length; i += 4) S.targets.push([flat[i], flat[i + 1], flat[i + 2], flat[i + 3]]);
}
once('tap-fullscreen', () => addEventListener('pointerup', (e) => {
  if (e.pointerType !== 'touch' || document.fullscreenElement || !S.targets.length) return;
  const canvas = document.querySelector('canvas');
  if (!canvas) return;
  const box = canvas.getBoundingClientRect();
  const x = e.clientX - box.left, y = e.clientY - box.top;
  if (S.targets.some(([x0, y0, x1, y1]) => x >= x0 && x <= x1 && y >= y0 && y <= y1)) {
    S.handledAt = performance.now();
    canvas.requestFullscreen?.({ navigationUI: 'hide' }).catch((err) => console.error('fullscreen', err));
  }
}, true));

/** Start the sound engine; called while the user's Run choice is being handled. */
export function relift_audio_start() { engine.start().catch((e) => console.error('audio', e)); }
export function relift_audio_volume(volume) { engine.setVolume(volume); }
export function relift_audio_muted(muted) { engine.setMuted(muted); }

installTestHook({ play: (program) => relift_run(program, []) });

const runTest = new URLSearchParams(location.search).has('runtest');

// egui controls are on the canvas, not in the DOM. Publish the current
// workflow control's actual layout so the test can exercise the same pointer path.
export function relift_test_run_target(name, left, top, right, bottom) {
  if (runTest) (S.runTargets ??= new Map()).set(name, {
    name, x: (left + right) / 2, y: (top + bottom) / 2,
    rect: [left, top, right, bottom], at: performance.now(),
  });
}

if (runTest) {
  window.RELIFT_RUN_TEST = {
    takeTarget: (name) => {
      const targets = S.runTargets;
      const target = targets?.get(name);
      if (!target) return null;
      targets.delete(name);
      if (performance.now() - target.at > 500) return null;
      return { name: target.name, x: target.x, y: target.y, rect: target.rect };
    },
    state: () => (S.run ? { area: S.run.area, scale: S.run.scale, picture: S.run.picture, queued: S.run.overlays.length, seen: S.run.seen, fullscreen: !!document.fullscreenElement } : null),
    events: () => S.run?.events.drain().length ?? 0,
  };
}