import { readFileSync } from 'node:fs';
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { runInNewContext } from 'node:vm';

const html = readFileSync(new URL('../index.html', import.meta.url), 'utf8');
const parser = () => {
    const match = html.match(/<script id="notice-parser">([\s\S]+?)<\/script>/);
    assert.ok(match, 'the standalone WASI host must expose the notice parser to its menu');
    return runInNewContext(`${match[1]}\nparseRuntimeNotices`);
};

test('WASI in-game menu offers Licenses and a notice reader', () => {
    assert.match(html, /id="game-licenses"[^>]*>Licenses</);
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
    assert.equal(notices[0].body.trim(), 'Text line\nsecond line');
    assert.equal(notices[0].links.length, 1);
    assert.equal(notices[0].links[0][1], 'https://example.org/source');
    assert.equal(notices[1].group, 'Game components');
    assert.equal(notices[1].body.trim(), 'Full new notice');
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
    assert.equal(notices[0].body.trim(), 'First line.\nSecond line.');
});

test('cut-off CRLF framing is rejected even after a complete line', () => {
    assert.throws(() => parser()(crlfFramed), /could not be read/);
});

const pageEnd = '<!-- /docgen:output -->';
const markdown = [
    '# Third-party licenses', '', 'Introductory text.', '',
    '<!-- docgen:output exec="scripts/licenses/render.sh" code=false -->',
    '## screen-shaders', '', 'Name: Filter Collection', 'Version: 1.2', 'SPDX: MIT',
    'Source: https://example.org/filters', 'Artifacts: cli, runtime', '',
    '````text', 'Permission.', '## Not a heading', '```', pageEnd, '````', '',
    '## launcher-ui', '', 'Name: Launcher only', 'Version: 3', 'SPDX: MIT',
    'Source: https://example.org/launcher', 'Artifacts: launcher', '', '```text', 'Some text.', '```', '',
    '## Relift CLI Rust dependencies', '', 'Inventory: cargo', '',
    '| Name | Version | License expression |', '| --- | --- | --- |',
    '', '### cli text 001', '', 'Sources: LICENSE-MIT', '',
    '````text', '## not-a-component', pageEnd, '```', '````', '',
].join('\r\n');

test('reads generated Markdown, preserving fence contents and ignoring launcher-only components', () => {
    const rows = parser()(markdown + pageEnd + '\r\n');
    assert.deepEqual(JSON.parse(JSON.stringify(rows)), [{
        title: 'Filter Collection', group: 'Screen shaders', license: 'MIT', links: [['Source', 'https://example.org/filters']],
        body: 'Permission.\n## Not a heading\n```\n' + pageEnd,
    }]);
});

test('rejects canonical Markdown cut off after a complete component', () => {
    assert.throws(() => parser()(markdown), /could not be read/);
});
