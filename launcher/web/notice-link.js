// Treat URL requests from the game worker as untrusted, even after menu validation.
export function noticeLink(raw, doc = document) {
  if (typeof raw !== 'string' || raw.length > 4096 || !/^https:\/\/[^/\s\\][^\s\\\x00-\x1f\x7f]*$/.test(raw)) return null;
  let url;
  try { url = new URL(raw); } catch { return null; }
  if (url.protocol !== 'https:' || !url.hostname) return null;
  const a = doc.createElement('a');
  a.href = url.href;
  a.target = '_blank';
  a.rel = 'noopener';
  a.textContent = 'Open license source in a new tab';
  return a;
}

export function openNoticeLink(raw) {
  const a = noticeLink(raw);
  if (!a) return;
  document.getElementById('relift-notice-link')?.remove();
  a.id = 'relift-notice-link';
  a.style.cssText = 'position:fixed;bottom:1rem;left:1rem;z-index:10000;background:#181a20;color:#b8d2ff;padding:.65rem';
  a.addEventListener('click', (e) => {
    if (e.isTrusted) setTimeout(() => a.remove(), 0);
  });
  document.body.append(a);
  // A noopener tab opened through a link provides no observable success signal.
  // Even transient activation does not prove the popup policy allowed the tab.
  if (a.showPopover) {
    a.popover = 'auto'; // Escape/light dismissal remains available
    a.addEventListener('toggle', (e) => { if (e.newState === 'closed') a.remove(); });
    a.style.cssText += ';inset:auto auto 1rem 1rem;margin:0';
    a.showPopover(); // keep the fallback reachable over a fullscreen game canvas
  }
  a.click();
}
