import { readFileSync } from 'node:fs';

export function viewerHtml() {
    const template = readFileSync(new URL('../index.html', import.meta.url), 'utf8');
    const source = readFileSync(new URL('../input.js', import.meta.url), 'utf8').trimEnd().replace(/^export /gm, '');
    const font = name => readFileSync(new URL(`../../../../assets/fonts/${name}`, import.meta.url)).toString('base64');
    return template.replace('RELIFT_MENU_FONT', font('NotoSans-Bold.ttf'))
        .replace('RELIFT_FONT_LICENSE', font('LICENSE-NotoSans.txt'))
        .replace("'RELIFT_BROWSER_INPUT';", () => source);
}
