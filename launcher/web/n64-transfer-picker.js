let database;

export const TRANSFER_PREPARE_ERROR = "Couldn't prepare the Transfer Pak. Your cartridge choice hasn't changed.";
export const TRANSFER_LOAD_ERROR = "Couldn't load your Transfer Pak cartridge. Try again.";
const SAVE_ERROR = "Couldn't save your Transfer Pak cartridge choice. Try again.";
const INVALID_CARTRIDGE = 'This file isn’t a usable Game Boy or Game Boy Color cartridge.';

function storage() {
  return database ??= new Promise((resolve, reject) => {
    const request = indexedDB.open('relift-n64-transfer-cartridges', 2);
    request.onupgradeneeded = () => {
      for (const name of ['cartridges', 'programs']) {
        if (!request.result.objectStoreNames.contains(name)) request.result.createObjectStore(name);
      }
    };
    request.onerror = () => reject(request.error);
    request.onsuccess = () => resolve(request.result);
  });
}

async function transaction(mode, use, store = 'cartridges') {
  const db = await storage();
  return new Promise((resolve, reject) => {
    const tx = db.transaction(store, mode);
    const request = use(tx.objectStore(store));
    tx.oncomplete = () => resolve(request.result);
    tx.onabort = () => reject(tx.error);
  });
}

export async function transferCartridges(key) {
  return Promise.allSettled([0, 1, 2, 3].map(port => transaction('readonly', s => s.get([key, port]))));
}

export const hasTransferProgram = key => transaction('readonly', s => s.getKey(key), 'programs');
export const transferProgram = key => transaction('readonly', s => s.get(key), 'programs');
export const rememberTransferProgram = (key, output) => transaction('readwrite', s => s.put(output, key), 'programs');

/** Match the mappers and dimensions the N64 Transfer Pak loader can open. */
export async function usableTransferCartridge(file) {
  if (file.size < 0x8000 || file.size > 0x800000) return false;
  const h = new Uint8Array(await file.slice(0, 0x150).arrayBuffer());
  const type = h[0x147], size = h[0x148], ramCode = h[0x149];
  const ram = [0, 0, 0x2000, 0x8000, 0x20000, 0x10000][ramCode];
  if (size > 8 || ramCode === 1 || ram === undefined) return false;
  const banks = 2 << size;
  if (banks * 0x4000 !== file.size) return false;
  let checksum = 0;
  for (let i = 0x134; i < 0x14d; i++) checksum = (checksum - h[i] - 1) & 0xff;
  if (h[0x14d] !== checksum) return false;
  let maxBanks, maxRam, hasRam;
  if (type <= 3) [maxBanks, maxRam, hasRam] = [type ? 128 : 2, 0x8000, type >= 2];
  else if (type === 5 || type === 6) [maxBanks, maxRam, hasRam] = [16, 0, false];
  else if (type >= 0x0f && type <= 0x13) [maxBanks, maxRam, hasRam] = [ram === 0x10000 ? 256 : 128, 0x10000, type !== 0x0f && type !== 0x11];
  else if (type >= 0x19 && type <= 0x1e) [maxBanks, maxRam, hasRam] = [512, type >= 0x1c ? 0x10000 : 0x20000, type !== 0x19 && type !== 0x1c];
  else if (type === 0x20 || type === 0xff) [maxBanks, maxRam, hasRam] = [64, 0x8000, true];
  else return false;
  return banks <= maxBanks && ram <= maxRam && hasRam === !!ram;
}

const panel = `<main><section class="mock" aria-label="Nintendo 64 settings">
  <header class="top"><div><strong>Nintendo 64</strong><div class="sub">Settings</div></div><button class="action" data-back-game type="button">Back to game</button></header>
  <div class="layout">
    <nav aria-label="Settings pages"><button type="button">Graphics</button><button type="button">Sound</button><button aria-current="page" type="button">Controls</button><button type="button">About</button></nav>
    <section class="choice detail" aria-labelledby="n64-transfer-controller">
      <h1><button class="back" data-back aria-label="Back to Controls" type="button">‹</button><span id="n64-transfer-controller"></span></h1>
      <div class="card"><h2>Transfer Pak</h2><p class="name" data-selected aria-live="polite"></p><div class="actions"><button class="action" data-pick type="button">Choose cartridge</button><button class="quiet" data-remove type="button" hidden>Remove</button></div><p class="error" data-problem role="alert" hidden></p></div>
      <p class="hint">Using a Transfer Pak adds about 0.7 MB to the game’s download.</p>
      <p class="hint">Your cartridge file isn’t uploaded. Changes take effect the next time you start the game.</p>
    </section>
  </div>
</section><input type="file" accept=".gb,.gbc" hidden></main>`;

export function makeTransferPicker(key, selected, port, loadingFailed, backToGame, prepare, navigate, update) {
  const ui = document.createElement('div');
  ui.className = 'rl-n64-transfer';
  ui.setAttribute('popover', 'manual');
  ui.innerHTML = panel;
  const css = document.createElement('link');
  css.rel = 'stylesheet';
  css.href = new URL('n64-transfer-picker.css', document.baseURI);
  ui.prepend(css);
  const $ = query => ui.querySelector(query);
  const pick = $('[data-pick]'), remove = $('[data-remove]'), input = $('input'), problem = $('[data-problem]');
  let busy = false;
  $('#n64-transfer-controller').textContent = `Controller ${port + 1}`;
  if (loadingFailed) {
    problem.textContent = TRANSFER_LOAD_ERROR;
    problem.hidden = false;
  }

  function redraw() {
    const file = selected[port];
    $('[data-selected]').textContent = file?.name ?? 'No cartridge chosen';
    pick.textContent = file ? 'Change cartridge' : 'Choose cartridge';
    remove.hidden = !file;
  }
  async function change(file) {
    if (busy) return;
    busy = pick.disabled = remove.disabled = true;
    ui.setAttribute('aria-busy', 'true');
    problem.hidden = true;
    let failure = TRANSFER_LOAD_ERROR;
    try {
      if (file && !await usableTransferCartridge(file)) {
        problem.textContent = INVALID_CARTRIDGE;
        problem.hidden = false;
        return;
      }
      failure = TRANSFER_PREPARE_ERROR;
      if (file) await prepare();
      if (!ui.isConnected) return;
      failure = SAVE_ERROR;
      await transaction('readwrite', s => file ? s.put(file, [key, port]) : s.delete([key, port]));
      selected[port] = file;
    } catch (error) {
      console.error('Transfer Pak storage', error);
      problem.textContent = failure;
      problem.hidden = false;
      return;
    } finally {
      busy = pick.disabled = remove.disabled = false;
      ui.removeAttribute('aria-busy');
    }
    update(port, file);
    redraw();
  }
  pick.onclick = () => {
    input.value = '';
    input.click();
  };
  input.onchange = () => { if (input.files[0]) void change(input.files[0]); };
  remove.onclick = () => void change();
  $('[data-back]').onclick = () => navigate(3);
  for (const button of ui.querySelectorAll('nav button')) {
    const page = ['Graphics', 'Sound', 'About', 'Controls'].indexOf(button.textContent);
    button.onclick = () => navigate(page);
  }
  $('[data-back-game]').onclick = backToGame;
  ui.onkeydown = e => {
    if (e.key === 'Escape') { e.preventDefault(); navigate(3); }
  };
  redraw();
  document.body.append(ui);
  if (typeof ui.showPopover === 'function') ui.showPopover();
  $('[data-back]').focus();
  return ui;
}
