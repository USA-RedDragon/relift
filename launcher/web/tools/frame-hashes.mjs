// Prints the sha256 of each of the first 40 frames the reference program draws, for the browser test to compare.
import fs from 'node:fs';
import crypto from 'node:crypto';
import { runFrames } from '../build.js';
const keys = Array.from({ length: 40 }, (_, i) => (i + 1 >= 10 && i + 1 <= 24 ? 1 : 0));
const { frames } = await runFrames({ module: await WebAssembly.compile(fs.readFileSync(process.argv[2])), keys });
console.log(JSON.stringify(frames.slice(0, 40).map((f) => crypto.createHash('sha256').update(f).digest('hex'))));
