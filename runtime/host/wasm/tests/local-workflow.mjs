// Headless Firefox BiDi, no page shims. Usage (Node 22+):
// node local-workflow.mjs RELIFT PACKAGE_DIR [SCREENSHOT_DIR]
// PACKAGE_DIR is the authored GB pad fixture from scripts/ci/wasm-host.py.
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {once} from 'node:events';
import {mkdirSync, mkdtempSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {pathToFileURL} from 'node:url';

const [relift, dir, shots] = process.argv.slice(2);
assert.ok(relift && dir, 'pass the relift executable and the streaming game package folder');
const folder = resolve(dir), html = join(folder, 'index.html');
const profile = mkdtempSync(join(tmpdir(), 'relift-firefox-'));
const ff = spawn(process.env.FIREFOX || 'firefox', ['--headless', '--no-remote', '--profile', profile,
    '--remote-debugging-port', '0', 'about:blank'], {stdio: ['ignore', 'ignore', 'pipe']});
const processes = [ff];

async function ready(child, stream, pattern) {
    const result = new Promise((done, fail) => {
        let log = '';
        child[stream].on('data', chunk => {
            log += chunk;
            const match = log.match(pattern);
            if (match) done(match[1]);
        });
        child.once('error', fail);
        child.once('exit', code => fail(Error(`process exited (${code}): ${log}`)));
    });
    return result;
}
const watchdog = setTimeout(() => {
    for (const p of processes) p.kill('SIGKILL');
    console.error('Firefox workflow timed out');
    process.exitCode = 1;
}, 45000);
let ws;
try {
    const endpoint = await ready(ff, 'stderr', /WebDriver BiDi listening on (ws:\/\/127\.0\.0\.1:\d+)/);
    ws = new WebSocket(`${endpoint}/session`);
    await once(ws, 'open');
    const pending = new Map();
    let next = 0;
    ws.addEventListener('message', ({data}) => {
        const msg = JSON.parse(data);
        if (!pending.has(msg.id)) return;
        const [done, fail] = pending.get(msg.id);
        pending.delete(msg.id);
        if (msg.type === 'error') fail(Error(`${msg.error}: ${msg.message}`));
        else done(msg.result);
    });
    ws.addEventListener('close', () => {
        for (const [, fail] of pending.values()) fail(Error('Firefox closed the BiDi connection'));
    });
    const send = (method, params = {}) => new Promise((done, fail) => {
        const id = ++next;
        pending.set(id, [done, fail]);
        ws.send(JSON.stringify({id, method, params}));
    });
    await send('session.new', {capabilities: {}});
    const {contexts: [{context}]} = await send('browsingContext.getTree');
    async function evaluate(expression, resultOwnership = 'none') {
        const result = await send('script.evaluate', {expression, target: {context}, awaitPromise: true, resultOwnership});
        if (result.type === 'exception') throw Error(result.exceptionDetails.text);
        return result.result;
    }
    const value = async expression => (await evaluate(expression)).value;
    async function pick(selector, file) {
        const element = await evaluate(`document.querySelector(${JSON.stringify(selector)})`, 'root');
        await send('input.setFiles', {context, element: {sharedId: element.sharedId}, files: [file]});
    }
    async function click(selector) {
        const rect = JSON.parse(await value(`(() => {
            const element = document.querySelector(${JSON.stringify(selector)});
            element.scrollIntoView({block: 'nearest'});
            return JSON.stringify(element.getBoundingClientRect());
        })()`));
        assert.ok(rect.width > 0 && rect.height > 0, `${selector} has no visible box`);
        await send('input.performActions', {context, actions: [{type: 'pointer', id: 'mouse', parameters: {pointerType: 'mouse'}, actions: [
            {type: 'pointerMove', x: Math.floor(rect.x + rect.width / 2), y: Math.floor(rect.y + rect.height / 2)},
            {type: 'pointerDown', button: 0}, {type: 'pointerUp', button: 0},
        ]}]});
    }
    async function shot(name) {
        if (!shots) return;
        mkdirSync(shots, {recursive: true});
        const {data} = await send('browsingContext.captureScreenshot', {context, origin: 'viewport'});
        writeFileSync(join(shots, `${name}.png`), Buffer.from(data, 'base64'));
    }
    const assertHiddenControls = async () => {
        assert.equal(await value(`JSON.stringify([...document.querySelectorAll('#game-menu [hidden]')]
            .filter(el => getComputedStyle(el).display !== 'none' || el.getClientRects().length || el.offsetHeight)
            .map(el => el.id))`), '[]', 'hidden elements must have no layout box');
    };
    const navigate = async (url, width, height) => {
        await send('browsingContext.setViewport', {context, viewport: {width, height}, devicePixelRatio: 1});
        await send('browsingContext.navigate', {context, url, wait: 'complete'});
    };
    const openNotices = async () => {
        if (await value('sharedMenu')) {
            await click('#licenses');
        } else {
            await click('#game-settings');
            assert.equal(await value('document.querySelector("#game-menu").open'), true);
            await assertHiddenControls();
            await click('#game-licenses');
        }
        assert.equal(await value('document.querySelector("#notice-heading").textContent'), 'Licenses');
        await assertHiddenControls();
        assert.equal(await value(`(async () => {
            const end = performance.now() + 5000;
            while (!document.querySelector('#notice-list button') && performance.now() < end)
                await new Promise(requestAnimationFrame);
            return document.querySelector('#notice-list h3')?.textContent;
        })()`), 'Screen shaders');
        assert.match(await value('document.querySelector("#notice-list button")?.textContent'), /librashader/);
    };
    const chooseGame = async () => {
        await pick('#notices-file', join(folder, 'licenses', 'runtime-NOTICES'));
        await pick('#file', join(folder, 'program.wasm'));
        await value('loaded.then(() => true)');
    };
    const regressions = [];
    function check(checkAssertion) {
        // Report all browser regressions from the same run.
        try { checkAssertion(); } catch (error) {
            if (!(error instanceof assert.AssertionError)) throw error;
            regressions.push(error.message);
        }
    }
    await navigate(pathToFileURL(html).href, 390, 844);
    assert.equal(await value('crossOriginIsolated'), false);
    await pick('#file', join(folder, 'program.wasm'));
    await value('loaded.then(() => true)');
    assert.equal(await value('document.querySelector("canvas").hidden'), true);
    const status = await value('document.querySelector("output").textContent');
    const backgrounds = JSON.parse(await value(`JSON.stringify([
        getComputedStyle(settingsButton).backgroundColor,
        getComputedStyle(document.querySelector('#file'), '::file-selector-button').backgroundColor,
        getComputedStyle(noticePicker, '::file-selector-button').backgroundColor,
    ])`));
    check(() => assert.deepEqual(backgrounds, Array(3).fill('rgb(138, 180, 255)'),
        'the picker buttons use the existing viewer accent button style'));
    await pick('#notices-file', join(folder, 'licenses', 'runtime-NOTICES'));
    await shot('file-status-390x844');
    await openNotices();
    await shot('file-list-390x844');
    assert.match(status, /needs to be served over HTTP from the packaged folder.*relift serve-web/);
    await click('#notice-list button');
    assert.match(await value('document.querySelector("#notice-text").textContent'), /Mozilla Public License Version 2\.0/);
    assert.equal(await value('document.querySelector("#resume-controls").hidden'), true);
    console.log('Firefox file picker: streaming game shows the HTTP requirement; Settings, Licenses and the reader work');

    const server = spawn(resolve(relift), ['serve-web', '--port', '0'], {cwd: folder, stdio: ['ignore', 'pipe', 'inherit']});
    processes.push(server);
    const origin = await ready(server, 'stdout', /(http:\/\/127\.0\.0\.1:\d+)/);
    const waitFrames = () => value(`(async () => {
        const end = performance.now() + 8000, start = window.relift?.frames ?? 0;
        while ((window.relift?.frames ?? 0) < start + 3 && performance.now() < end) await new Promise(requestAnimationFrame);
        if ((window.relift?.frames ?? 0) < start + 3) throw Error(document.querySelector('output').textContent);
        return window.relift.frames;
    })()`);
    for (const [w, h] of [[1280, 800], [390, 844]]) {
        await navigate(`${origin}/index.html`, w, h);
        assert.equal(await value('crossOriginIsolated'), true);
        await chooseGame();
        await waitFrames();
        assert.equal(await value('document.querySelector("canvas").hidden'), false);
        const waitMenu = open => value(`(async () => {
            const end = performance.now() + 8000;
            while ((settingsButton.textContent === 'Back to game') !== ${open} && performance.now() < end)
                await new Promise(requestAnimationFrame);
            return !gameMenu.open && (settingsButton.textContent === 'Back to game') === ${open}
                && document.activeElement === canvas;
        })()`);
        const toggle = `for (const type of ['keydown', 'keyup'])
            window.dispatchEvent(new KeyboardEvent(type, {code: 'F1', key: 'F1'}));`;
        const keyState = JSON.parse(await value(`(() => {
            window.dispatchEvent(new KeyboardEvent('keydown', {code: 'KeyZ', key: 'z'}));
            const held = heldKeys.has('KeyZ');
            ${toggle}
            const onOpen = heldKeys.has('KeyZ');
            window.dispatchEvent(new KeyboardEvent('keyup', {code: 'KeyZ', key: 'z'}));
            return JSON.stringify({held, onOpen});
        })()`));
        assert.deepEqual(keyState, {held: true, onOpen: false});
        assert.equal(await waitMenu(true), true, 'F1 opens the runtime menu');
        assert.equal(await value(`(() => { ${toggle} return heldKeys.size; })()`), 0);
        assert.equal(await waitMenu(false), true, 'F1 resumes the game');
        await waitFrames();
        await click('#game-settings');
        assert.equal(await waitMenu(true), true, 'Settings opens the runtime menu');
        await shot(`runtime-settings-${w}x${h}`);
        assert.equal(await value(`(async () => {
            const before = relift.frames;
            for (let i = 0; i < 4; i++) await new Promise(requestAnimationFrame);
            return overlay.width > 0 && overlay.height > 0 && relift.frames === before;
        })()`), true);
        await click('#game-settings');
        assert.equal(await waitMenu(false), true, 'Back to game resumes the game');
        await waitFrames();
        await click('#licenses');
        await send('input.performActions', {context, actions: [{type: 'key', id: 'keyboard', actions: [
            {type: 'keyDown', value: '\uE00C'}, {type: 'keyUp', value: '\uE00C'},
        ]}]});
        await shot(`settings-${w}x${h}`);
        const box = JSON.parse(await value(`(() => {
            const {left, right, top, bottom, width, height} = licenseButton.getBoundingClientRect();
            return JSON.stringify({left, right, top, bottom, width, height, viewportWidth: innerWidth,
                viewportHeight: innerHeight, scrollWidth: gameMenu.scrollWidth, clientWidth: gameMenu.clientWidth});
        })()`));
        assert.deepEqual([box.viewportWidth, box.viewportHeight], [w, h]);
        check(() => assert.ok(box.scrollWidth <= box.clientWidth,
            `${w}x${h}: Settings scrollWidth ${box.scrollWidth} exceeds clientWidth ${box.clientWidth}`));
        check(() => assert.ok(box.width > 0 && box.height > 0 && box.left >= 0 && box.right <= w && box.top >= 0 && box.bottom <= h,
            `${w}x${h}: visible Licenses button is outside the viewport: ${JSON.stringify(box)}`));
        const identity = JSON.parse(await value(`(() => {
            const title = document.querySelector('#game-title'), subtitle = document.querySelector('#game-identity-subtitle');
            const header = document.querySelector('#game-identity'), key = document.querySelector('#resume-controls kbd');
            return JSON.stringify({title: title?.textContent, subtitle: subtitle?.textContent,
                visible: !!header?.getClientRects().length, icon: !!header?.querySelector('svg'),
                key: key?.textContent, keyVisible: !!key?.getClientRects().length,
                keyLeftOfButton: !!key?.getClientRects().length &&
                    key.getBoundingClientRect().right < resumeGame.getBoundingClientRect().left,
                bordered: !!key && parseFloat(getComputedStyle(key).borderTopWidth) > 0});
        })()`));
        check(() => assert.deepEqual(identity, {title: 'RELIFTCB', subtitle: 'Settings', visible: w !== 390,
            icon: true, key: 'F1', keyVisible: w !== 390, keyLeftOfButton: w !== 390, bordered: true},
            `${w}x${h}: desktop game identity and F1 keycap`));
        const licenseButtonSubtitle = await value('licenseButton.querySelector("small")?.textContent');
        check(() => assert.equal(licenseButtonSubtitle, 'Third-party notices', `${w}x${h}: Settings Licenses row subtitle`));
        await click('#notice-back');
        await openNotices();
        const listStyle = JSON.parse(await value(`JSON.stringify({
            hasRightChevron: !!noticeList.querySelector('button svg[aria-hidden="true"]'),
            subtitleIndent: parseFloat(getComputedStyle(noticeSub).marginLeft),
            keycaps: [...noticeHint.querySelectorAll('kbd')].filter(el => el.getClientRects().length &&
                parseFloat(getComputedStyle(el).borderTopWidth) > 0).length,
            visibleGroups: [...noticeHint.children].filter(el => el.getClientRects().length).length,
        })`));
        check(() => assert.deepEqual(listStyle, {
            hasRightChevron: true, subtitleIndent: w === 390 ? 40 : 0,
            keycaps: w === 390 ? 3 : 6, visibleGroups: w === 390 ? 1 : 3,
        }, `${w}x${h}: the list shows chevrons, subtitle alignment and responsive footer keycaps`));
        const listBack = await value('!!noticeBack.getClientRects().length');
        check(() => assert.equal(listBack, w === 390, `${w}x${h}: only portrait list has the back chevron`));
        if (w === 390) {
            const listEdges = JSON.parse(await value(`(() => {
                const {left, right} = noticeList.querySelector('button').getBoundingClientRect();
                return JSON.stringify([left, right]);
            })()`));
            check(() => assert.deepEqual(listEdges, [box.left, box.right],
                'portrait Settings and Licenses rows align on both sides'));
        }
        await shot(`list-${w}x${h}`);
        await click('#notice-list button');
        const sourceLinks = await value(`(() => {
            const links = [...noticeLinks.querySelectorAll('a')];
            return links.length > 0 && links.every(a =>
                a.querySelector('svg[aria-hidden="true"] path')?.getAttribute('d') ===
                    'M10 4H4v12h12v-6M10 4h6v6M16 4 9 11' && !a.textContent.includes('↗'));
        })()`);
        check(() => assert.equal(sourceLinks, true, `${w}x${h}: source links use the approved boxed icon`));
        const titleLayout = JSON.parse(await value(`(() => {
            const range = document.createRange();
            range.selectNodeContents(noticeHeading);
            return JSON.stringify({display: getComputedStyle(noticeHeading.parentElement).display,
                leftEdges: [...range.getClientRects()].map(rect => rect.left)});
        })()`));
        check(() => assert.equal(titleLayout.display, 'flex', `${w}x${h}: back button and reader title use a flex row`));
        if (w === 390) check(() => assert.ok(titleLayout.leftEdges.length >= 2 &&
            titleLayout.leftEdges.every(left => left === titleLayout.leftEdges[0]),
        'the wrapped portrait reader title is aligned on the left'));
        await assertHiddenControls();
        assert.match(await value('document.querySelector("#notice-text").textContent'), /Mozilla Public License Version 2\.0/);
        await shot(`reader-${w}x${h}`);
        assert.equal(await value(`(async () => {
            const before = noticeReader.scrollTop;
            window.dispatchEvent(new KeyboardEvent('keydown', {code: 'PageDown', key: 'PageDown', cancelable: true}));
            await new Promise(requestAnimationFrame);
            return noticeReader.scrollTop > before;
        })()`), true, 'PageDown scrolls the notice reader');
        await shot(`scroll-${w}x${h}`);
        await click('#notice-back');
        assert.equal(await value('document.activeElement === document.querySelector("#notice-list button")'), true);
        await shot(`back-${w}x${h}`);
        assert.equal(await value(`(async () => {
            // Drain any frame in flight when opening the modal, then check the paused frame count.
            for (let i = 0; i < 4; i++) await new Promise(requestAnimationFrame);
            const before = relift.frames;
            for (let i = 0; i < 4; i++) await new Promise(requestAnimationFrame);
            return before === relift.frames;
        })()`), true);
        if (w === 390) await click('#notice-back');
        else await send('input.performActions', {context, actions: [{type: 'key', id: 'keyboard', actions: [
            {type: 'keyDown', value: '\uE00C'}, {type: 'keyUp', value: '\uE00C'}, // Escape
        ]}]});
        assert.equal(await value('noticeHeading.textContent'), 'Settings');
        await click('#notice-back');
        await waitFrames();
        console.log(`Firefox HTTP picker ${w}x${h}: frames run, pause in the menu, and resume; hidden controls have no boxes`);
        await navigate(`${origin}/index.html`, w, h);
        await pick('#file', join(folder, 'program.wasm'));
        await waitFrames();
        await click('#licenses');
        assert.match(await value('noticeList.textContent'), /license notices file is missing/i);
        await assertHiddenControls();
        await shot(`missing-${w}x${h}`);
    }
    await navigate(`${origin}/index.html?module=program.wasm`, 1280, 800);
    await waitFrames();
    await openNotices();
    console.log('Firefox HTTP URL: the packaged program and sibling notice also load without a picker');
    assert.deepEqual(regressions, [], `Browser regressions:\n${regressions.join('\n')}`);
} finally {
    ws?.close();
    for (const p of processes.reverse()) {
        if (p.pid && p.exitCode === null && p.signalCode === null) {
            const exited = once(p, 'exit');
            p.kill();
            await exited;
        }
    }
    clearTimeout(watchdog);
    rmSync(profile, {recursive: true, force: true});
}
