import { readFileSync } from 'node:fs';

export function viewerHtml() {
    const template = readFileSync(new URL('../index.html', import.meta.url), 'utf8');
    const source = readFileSync(new URL('../input.js', import.meta.url), 'utf8').trimEnd().replace(/^export /gm, '');
    return template.replace("'RELIFT_BROWSER_INPUT';", () => source);
}
