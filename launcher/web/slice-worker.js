// An undecodable request has no usable id. Retire the whole session on the page.
self.addEventListener('messageerror', () => self.postMessage({ fatal: true }));

// One request per sink credit. The File is a cloneable handle, not a byte array.
self.onmessage = async ({ data: { id, file, start, end } }) => {
  try {
    if (!(file instanceof File) || !Number.isSafeInteger(start) || !Number.isSafeInteger(end) ||
        start < 0 || end <= start || end > file.size || end - start > 1024 * 1024) {
      throw new RangeError('Invalid slice');
    }
    const bytes = await file.slice(start, end).arrayBuffer();
    self.postMessage({ id, bytes }, [bytes]);
  } catch (error) {
    self.postMessage({ id, error: String(error) });
  }
};
