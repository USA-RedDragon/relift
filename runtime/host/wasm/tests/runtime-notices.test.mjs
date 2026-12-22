import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createHash } from 'node:crypto';
import { execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { runInNewContext } from 'node:vm';

const html = readFileSync(new URL('../index.html', import.meta.url), 'utf8');
const parser = () => {
    const match = html.match(/<script id="notice-parser">([\s\S]+?)<\/script>/);
    assert.ok(match, 'the standalone WASI host must expose the notice parser to its menu');
    const payload = html.match(/<script id="notice-wasm" type="application\/octet-stream" data-source="[^"]+">([\s\S]+?)<\/script>/);
    assert.ok(payload, 'standalone page embeds its compiled C parser for offline use');
    const context = { atob, TextDecoder, document: { getElementById: () => ({ textContent: payload[1] }) } };
    const parse = runInNewContext(`${match[1]}\nparseRuntimeNotices`, context);
    return text => parse(typeof text === 'string' ? new TextEncoder().encode(text) : text);

};

test('WASI in-game menu offers Licenses and a notice reader', () => {
    assert.match(html, /id="game-licenses"[^>]*><span>Licenses<small>Third-party notices<\/small>/);
    assert.match(html, /id="notice-reader"/);
});

test('bundled sections become grouped rows, with all their text and HTTPS-only links', () => {
    const text = [
        'Notes', '===== New core =====', 'Source in relift: core/NOTICE', '', 'Full new notice', '',
        '===== Shader =====', 'Group: Screen shaders', 'License: MIT',
        'Link: Source | https://example.org/source', 'Link: No | file:///unrelated', '', 'Text line', 'second line', '',
    ].join('\r\n');
    const notices = parser()(text);
    assert.deepEqual(Array.from(notices, n => n.title), ['Shader', 'New core']);
    assert.equal(notices[0].group, 'Screen shaders');
    assert.equal(notices[0].license, 'MIT');
    assert.equal(notices[0].body, 'Text line\nsecond line\n');
    assert.equal(notices[0].links.length, 1);
    assert.equal(notices[0].links[0][1], 'https://example.org/source');
    assert.equal(notices[1].group, 'Game components');
    assert.equal(notices[1].body, 'Full new notice\n\n');
});

test('no notices is distinct from a malformed file', () => {
    const parse = parser();
    assert.equal(parse(null), null);
    assert.throws(() => parse('no header'), /could not be read/);
    assert.throws(() => parse('===== Empty =====\n'), /could not be read/);
    const versioned = 'Relift runtime source-component notices\nRuntime notice format: 1\n\n'
        + '===== Fixture =====\n\nA complete line.\n';
    assert.throws(() => parse(versioned), /could not be read/);
    assert.equal(parse(versioned + '\n---- End of relift runtime notices ----\n')[0].body.trim(), 'A complete line.');
});

const crlfFramed = 'Relift runtime source-component notices\r\nRuntime notice format: 1\r\n\r\n'
    + '===== Fixture =====\r\nLicense: MIT\r\n\r\nFirst line.\r\nSecond line.\r\n';

test('complete CRLF framing is stripped and the body is normalized', () => {
    const notices = parser()(crlfFramed + '---- End of relift runtime notices ----\r\n');
    assert.equal(notices[0].body, 'First line.\nSecond line.\n');
});

test('cut-off CRLF framing is rejected even after a complete line', () => {
    assert.throws(() => parser()(crlfFramed), /could not be read/);
});


const pageEnd = '<!-- /docgen:output -->';
const pageHeader = '# Third-party licenses\n\nText outside the generated section.\n\n'
    + '<!-- docgen:output exec="scripts/licenses/render.sh" code=false -->\n';
function component({ id, name = 'Filter Collection', source = 'https://example.org/filters',
    artifacts = 'cli, runtime', body = `Permission.\n## Not a heading\n\x60\x60\x60\n${pageEnd}\n` }) {
    const digest = createHash('sha256').update(body).digest('hex');
    return `<!-- relift:component ${id} ${Buffer.byteLength(body)} ${digest} -->\n## ${id}\n\n`
        + `Name: ${name}\nVersion: 1.2\nSPDX: MIT\nSource: ${source}\nArtifacts: ${artifacts}\n\n`
        + '````text\n' + body + '````\n' + `<!-- relift:end-component ${id} -->\n\n`;
}
const cargoBody = '{}\n';
const cargoDigest = createHash('sha256').update(cargoBody).digest('hex');
const cargoFrame = `<!-- relift:cargo-identities-v1 cli-cargo-identities ${Buffer.byteLength(cargoBody)} ${cargoDigest} -->\n`
    + `<!--\n${cargoBody}-->\n<!-- relift:end-cargo-identities-v1 cli-cargo-identities -->`;
const inventory = [
    '## Relift CLI Rust dependencies', '', 'Inventory: cargo', '', cargoFrame, '',
    '| Name | Version | License expression | Release targets | Full texts |', '| --- | --- | --- | --- | --- |',
    '', '### cli text 001', '', 'Sources: LICENSE-MIT', '',
    '````text', '## not-a-component', pageEnd, '```', '````', '',
].join('\n');
const markdown = pageHeader + component({ id: 'screen-shaders' })
    + component({ id: 'launcher-ui', name: 'Launcher only', artifacts: 'launcher' }) + inventory;

test('reads generated Markdown, preserving fence contents and ignoring launcher-only components', () => {
    const rows = parser()(markdown + pageEnd + '\n');
    assert.deepEqual(JSON.parse(JSON.stringify(rows)), [{
        title: 'Filter Collection', group: 'Screen shaders', license: 'MIT', links: [['Source', 'https://example.org/filters']],
        body: 'Permission.\n## Not a heading\n```\n' + pageEnd + '\n',
    }]);
});

test('rejects a Cargo inventory without its identity frame', () => {
    assert.throws(() => parser()(markdown.replace(cargoFrame, '') + pageEnd + '\n'), /could not be read/);
});

test('rejects canonical Markdown cut off after a complete component', () => {
    assert.throws(() => parser()(markdown), /could not be read/);
});

const corpus = JSON.parse(readFileSync(new URL('../../../core/tests/fixtures/notice-markdown.corpus.json', import.meta.url), 'utf8'));
test('accepts the intact baseline of the shared malformed corpus', () => {
    assert.equal(parser()(corpus.valid).length, 2);
});
for (const [name, bytes] of Object.entries(corpus.invalid)) {
    test(`shared malformed corpus: ${name}`, () => assert.throws(() => parser()(bytes), /could not be read/));
}

test('validates a CRLF notice body before normalizing the display line endings', () => {
    const body = 'Actual notice.\r\n<!-- relift:component not-a-component -->\r\n';
    const document = pageHeader + component({id: 'fixture', body}) + pageEnd + '\n';
    const parse = parser();
    assert.equal(parse(document)[0].body, body.replaceAll('\r\n', '\n'));
    assert.throws(() => parse(document.replaceAll('\r\n', '\n')), /could not be read/);
});

test('the input byte limit is exclusive, including multibyte text', () => {
    const prefix = '===== Fixture =====\n\n';
    const text = prefix + 'é'.repeat((16 * 1024 * 1024 - prefix.length - 1) / 2) + '\n';
    assert.equal(Buffer.byteLength(text), 16 * 1024 * 1024);
    assert.throws(() => parser()(text), /could not be read/);
});

test('non-HTTPS or control characters suppress the link, not the component', () => {
    const parse = parser();
    for (const source of ['http://example.org/source', 'https://example.org/\u0001filters', 'https://example.org/\u00a0']) {
        const rows = parse(pageHeader + component({id: 'fixture', source}) + pageEnd + '\n');
        assert.equal(rows.length, 1);
        assert.equal(rows[0].links.length, 0);
    }
});

test('the embedded wasm matches the C parser sources', () => {
    execFileSync('python3', ['-I', fileURLToPath(new URL('../build-notice-parser.py', import.meta.url)), '--check']);
});

test('the source check rejects a stale fingerprint even when the embedded Wasm is unchanged', () => {
    const script = fileURLToPath(new URL('../build-notice-parser.py', import.meta.url));
    const scratch = mkdtempSync(join(tmpdir(), 'relift-notice-stale-'));
    try {
        const path = join(scratch, 'index.html');
        const altered = html.replace(/(<script id="notice-wasm"[^>]* data-source=")([0-9a-f])/, (_, prefix, c) => prefix + (c === '0' ? '1' : '0'));
        assert.notEqual(altered, html);
        writeFileSync(path, altered);
        assert.throws(() => execFileSync('python3', ['-I', script, '--check', '--html', path], { stdio: 'pipe' }), /notice parser payload is stale/);
    } finally {
        rmSync(scratch, { recursive: true, force: true });
    }
});

test('the pinned rebuild rejects changed Wasm bytes with a matching source digest',
    { skip: !process.env.RELIFT_NOTICE_CHECK_REBUILD }, () => {
        const script = fileURLToPath(new URL('../build-notice-parser.py', import.meta.url));
        const check = (...args) => execFileSync('python3', ['-I', script, ...args], { stdio: 'pipe' });
        check('--check-rebuild');
        const scratch = mkdtempSync(join(tmpdir(), 'relift-notice-test-'));
        try {
            const path = join(scratch, 'index.html');
            const altered = html.replace(/(<script id="notice-wasm"[^>]*>)([\s\S]*?)(<\/script>)/,
                (_, before, payload, after) => {
                    // Append an empty custom section: Wasm still validates, the payload bytes differ.
                    const bytes = Buffer.concat([Buffer.from(payload, 'base64'), Buffer.from([0, 1, 0])]);
                    assert.ok(WebAssembly.validate(bytes));
                    return `${before}\n${bytes.toString('base64')}\n${after}`;
                });
            writeFileSync(path, altered);
            check('--check', '--html', path);
            assert.throws(() => check('--check-rebuild', '--html', path), /embedded notice parser Wasm differs/);
        } finally {
            rmSync(scratch, { recursive: true, force: true });
        }
    });

const canonical = process.env.RELIFT_NOTICE_MARKDOWN;
test('reads the canonical page, keeps SoftFloat, and refuses a removed real fence', { skip: !canonical }, () => {
    const bytes = readFileSync(canonical);
    const parse = parser();
    const rows = parse(bytes);
    assert.ok(rows.length > 0);
    if (process.env.RELIFT_NOTICE_MARKDOWN_ROWS) assert.equal(rows.length, Number(process.env.RELIFT_NOTICE_MARKDOWN_ROWS));
    const softfloat = rows.find(row => row.title.includes('SoftFloat'));
    assert.ok(softfloat);
    assert.equal(softfloat.links.length, 0);
    const broken = bytes.toString('utf8').replace(/\n`+\n(?=<!-- relift:end-component ares-gba -->)/, '\n');
    assert.ok(Buffer.byteLength(broken) < bytes.length);
    assert.throws(() => parse(broken), /could not be read/);
});
