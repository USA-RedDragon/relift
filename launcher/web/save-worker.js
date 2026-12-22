let state, buffer, writable, created, parent, name;
const decoder = new TextDecoder();

async function waitChange(value) {
  if (Atomics.waitAsync) {
    const wait = Atomics.waitAsync(state, 0, value);
    if (wait.async) await wait.value;
  } else {
    await new Promise(resolve => setTimeout(resolve, 4));
  }
}

async function abort() {
  if (writable) await writable.abort().catch(() => {});
  writable = null;
  if (created && parent) await parent.removeEntry(name).catch(() => {});
  created = false;
}

async function operation(command, length) {
  if (command === 1 || command === 4) {
    const { path, scope } = JSON.parse(decoder.decode(buffer.slice(0, length)));
    const legacy = /^\/data\/(?:relift\/(?:games\/[^/]+\/)?)?settings\.json(?:\.tmp)?$/;
    const root = scope.legacy && legacy.test(path) ? 'relift-data' : scope.root;
    if (!root) throw new Error('No durable save destination');
    const parts = path.split('/').filter(Boolean).slice(1);
    name = parts.pop();
    parent = await (await navigator.storage.getDirectory()).getDirectoryHandle(root, { create: command === 1 });
    for (const part of parts) parent = await parent.getDirectoryHandle(part, { create: command === 1 });
    if (command === 4) {
      try { await parent.removeEntry(name); } catch (e) { if (e.name !== 'NotFoundError') throw e; }
      return;
    }
    let handle;
    try { handle = await parent.getFileHandle(name); created = false; }
    catch (e) { if (e.name !== 'NotFoundError') throw e; handle = await parent.getFileHandle(name, { create: true }); created = true; }
    writable = await handle.createWritable();
  } else if (command === 2) {
    await writable.write(buffer.slice(0, length));
  } else if (command === 3) {
    await writable.close();
    writable = null;
    created = false;
  }
}

onmessage = ({ data }) => {
  state = new Int32Array(data, 0, 2);
  buffer = new Uint8Array(data, 8);
  postMessage({ ready: true });
  void (async () => {
    for (;;) {
      const command = Atomics.load(state, 0);
      if (command <= 0) { await waitChange(command); continue; }
      let ok = true;
      try { await operation(command, Atomics.load(state, 1)); }
      catch (error) {
        ok = false; await abort(); console.error('save worker', error);
        const message = new TextEncoder().encode(String(error));
        buffer.set(message.subarray(0, buffer.length));
        Atomics.store(state, 1, Math.min(message.length, buffer.length));
      }
      Atomics.store(state, 0, ok ? 0 : -1);
      Atomics.notify(state, 0);
    }
  })();
};
