import { readFileSync } from 'node:fs';
import { test } from 'node:test';
import assert from 'node:assert/strict';

test('the page creates only HTTPS links in a new tab without an opener', async () => {
    const { noticeLink } = await import('../notice-link.js');
    const doc = { createElement: (tag) => ({ tag }) };
    for (const unsafe of ['javascript:alert(1)', 'http://example.org', 'https:///example.org', 'https://', 'https://a\\b'])
        assert.equal(noticeLink(unsafe, doc), null);
    assert.deepEqual(noticeLink('https://example.org/source', doc), {
        tag: 'a', href: 'https://example.org/source', target: '_blank', rel: 'noopener',
        textContent: 'Open license source in a new tab',
    });
});
import { runStream } from '../build.js';
import { encode, keyMessage, KIND, pointerMessage } from '../events.js';

test('controller requests attempt a tab without transient activation and retain the fallback link', async () => {
    const { openNoticeLink } = await import('../notice-link.js');
    const opened = [], appended = [];
    const a = { style: {}, addEventListener() {}, click() { opened.push(this.href); }, remove() {} };
    const doc = { createElement: () => a, getElementById: () => null, body: { append: link => appended.push(link) } };
    globalThis.document = doc;
    Object.defineProperty(navigator, 'userActivation', { configurable: true, value: { isActive: false } });
    try {
        openNoticeLink('https://example.org/source');
    } finally {
        delete globalThis.document;
        delete navigator.userActivation;
    }
    assert.deepEqual(opened, ['https://example.org/source']);
    assert.deepEqual(appended, [a]);
});

test('blocked popup retains a fallback even with transient activation', async () => {
    const { openNoticeLink } = await import('../notice-link.js');
    let connected = false, attempted = false;
    const a = { style: {}, addEventListener() {}, click() { attempted = true; }, remove() { connected = false; } };
    globalThis.document = { createElement: () => a, getElementById: () => null,
        body: { append() { connected = true; } } };
    Object.defineProperty(navigator, 'userActivation', { configurable: true, value: { isActive: true } });
    try {
        openNoticeLink('https://example.org/source');
        await new Promise(resolve => setTimeout(resolve, 0));
        assert.equal(attempted, true);
        assert.equal(connected, true);
    } finally {
        delete globalThis.document;
        delete navigator.userActivation;
    }
});

const program = process.env.RELIFT_PAD_PROGRAM;
const f1 = keyMessage({code: "F1", shiftKey: false}, true);
const press = (idx) => [encode(KIND.nav, idx, 1), encode(KIND.nav, idx, 0)];
const fixture = new TextEncoder().encode('===== Fixture shader =====\nGroup: Screen shaders\nLicense: MIT\n\n'
    + Array.from({length: 80}, (_, i) => `Permission paragraph ${i} retains its full text.`).join('\n\n') + '\n');

test('the built WASI game opens and scrolls its shipped notice, then restores list focus',
    { skip: !program && 'set RELIFT_PAD_PROGRAM to a game linked with this menu' }, async () => {
        const frames = new Map();
        const steps = [
            [encode(KIND.view, 390, 844, 1000), f1],  // F1: pause
            press(4),                                   // A: Settings
            press(7),                                   // previous from Graphics: Licenses
            press(4),                                   // A: open fixture
            [encode(KIND.wheel, 800)],                   // wheel scrolls text
            [encode(KIND.axes, 0, 0, 32767)],            // right stick advances further
            press(5),                                   // B: back to list
            press(4),                                   // A: same fixture from the top
        ];
        let step = -1;
        const result = await runStream({
            module: await WebAssembly.compile(readFileSync(program)),
            files: [['licenses/runtime-NOTICES', fixture]],
            nextEvents: () => Buffer.concat(steps[++step] ?? []),
            nextKeys: () => step > steps.length ? null : 0,
            onOverlay: bytes => frames.set(step, Buffer.from(bytes)),
            onFrame: () => {},
        });
        assert.equal(result.code, 0);
        for (const index of [2, 3, 4, 5, 6, 7]) assert.ok(frames.has(index), `missing menu frame ${index} of ${[...frames.keys()]}`);
        assert.notDeepEqual(frames.get(2), frames.get(3), 'reader must look different from list');
        assert.notDeepEqual(frames.get(3), frames.get(4), 'the wheel must scroll');
        assert.notDeepEqual(frames.get(4), frames.get(5), 'the right stick must scroll');
        assert.deepEqual(frames.get(2), frames.get(6), 'Back must restore list focus and scroll');
        assert.deepEqual(frames.get(3), frames.get(7), 'reopened notice starts at top');
    });

const links = new TextEncoder().encode('===== Fixture =====\nLicense: MIT\n'
    + 'Link: Source | https://example.org/source\nLink: Unsafe | http://example.org/unsafe\n\nText.\n');

test('the WASI notice link responds to pointer and controller A',
    { skip: !program && 'set RELIFT_PAD_PROGRAM to a game linked with this menu' }, async () => {
        const opened = [];
        const area = { x: 0, y: 0, w: 390, h: 844 };
        const click = (type) => pointerMessage({ type, pointerType: 'mouse', clientX: 22, clientY: 105 }, area, 1);
        const pad = (button) => [encode(KIND.pad, button, 1), encode(KIND.pad, button, 0)];
        const steps = [
            [encode(KIND.view, 390, 844, 1000), f1],
            press(4), press(7), press(4),
            [click('pointerdown'), click('pointerup')],
            pad(15), pad(0), // D-pad right selects the link; south is A (accept)
        ];
        let step = -1;
        const result = await runStream({
            module: await WebAssembly.compile(readFileSync(program)),
            files: [['licenses/runtime-NOTICES', links]],
            nextEvents: () => Buffer.concat(steps[++step] ?? []),
            nextKeys: () => step > steps.length ? null : 0,
            onOpenURL: url => opened.push([step, url]),
            onFrame: () => {},
        });
        assert.equal(result.code, 0);
        assert.deepEqual(opened, [[4, 'https://example.org/source'], [6, 'https://example.org/source']]);
    });
