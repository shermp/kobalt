// Run in an isolated world by the standalone PAG3.1 probe.
const settle = async () => {
    document.documentElement.getBoundingClientRect();
    await new Promise(requestAnimationFrame);
    await new Promise(requestAnimationFrame);
};
const queries = {
    paged: '(overflow-block: paged)', scroll: '(overflow-block: scroll)',
    screen: 'screen', print: 'print', narrow: '(max-width: 500px)'
};
if (!globalThis.pag3Queries) {
    globalThis.pag3Events = [];
    globalThis.pag3Queries = Object.fromEntries(Object.entries(queries).map(([key, query]) => {
        const media = matchMedia(query);
        media.addEventListener('change', event => globalThis.pag3Events.push([key, event.matches]));
        return [key, media];
    }));
}
// Observe mode/geometry invalidation before this probe mutates any stylesheet.
await settle();
const preMutation = {
    fresh: Object.fromEntries(Object.entries(queries).map(([key, query]) => [key, matchMedia(query).matches])),
    retained: Object.fromEntries(Object.entries(globalThis.pag3Queries).map(([key, media]) => [key, media.matches])),
    styles: Object.fromEntries(Object.keys(queries).map(key => [key, getComputedStyle(document.documentElement).getPropertyValue('--' + key).trim()]))
};
const rules = [
    ['none', ''],
    ['margins-size', '@page { size: 300px 400px; margin: 17px 29px 31px 43px; background: red; }'],
    ['first', '@page :first { margin: 53px; size: 250px 350px; }'],
    ['left-right', '@page :left { margin-left: 61px; } @page :right { margin-right: 73px; }'],
    ['blank', '@page :blank { margin: 83px; }'],
    ['named', '@page chapter { size: 270px 370px; margin: 97px; } #named { page: chapter; }'],
    ['counters', '@page { counter-reset: page 10; counter-increment: page; }'],
    ['margin-box', '@page { margin: 101px; @top-center { content: "PAG3 MARGIN" counter(page); background: red; } }']
];
const [name, css] = staticMargins ? ["static-margins", ""] : rules[caseIndex];
let style = document.getElementById('pag3-page-rule');
if (!style) {
    style = document.createElement('style');
    style.id = 'pag3-page-rule';
    document.head.append(style);
}
style.textContent = css;
await settle();
const root = document.documentElement;
const rects = () => Object.fromEntries(Array.from(document.querySelectorAll('section'), element =>
    [element.id, Array.from(element.getClientRects(), r => [r.x, r.y, r.width, r.height])]));
const samples = [];
for (const x of [0, innerWidth, innerWidth * 2]) {
    scrollTo(x, 0);
    await settle();
    samples.push({requested: x, actual: scrollX, rects: rects()});
}
scrollTo(capture * innerWidth, 0);
await settle();
const computed = getComputedStyle(root);
const parsed = Array.from(style.sheet.cssRules, rule => ({
    type: rule.type, selector: rule.selectorText ?? null, text: rule.cssText,
    descriptors: rule.style ? Object.fromEntries(Array.from(rule.style, key => [key, rule.style.getPropertyValue(key)])) : null,
    nested: rule.cssRules ? Array.from(rule.cssRules, child => child.cssText) : null
}));
return JSON.stringify({name, input: css, parsed, preMutation,
    retained: Object.fromEntries(Object.entries(globalThis.pag3Queries).map(([key, media]) => [key, media.matches])),
    fresh: Object.fromEntries(Object.entries(queries).map(([key, query]) => [key, matchMedia(query).matches])),
    styles: Object.fromEntries(Object.keys(queries).map(key => [key, computed.getPropertyValue('--' + key).trim()])),
    events: globalThis.pag3Events.splice(0), viewport: [innerWidth, innerHeight],
    extent: [root.scrollWidth, root.scrollHeight], paintedScroll: scrollX, samples,
    namedPage: getComputedStyle(document.getElementById('named')).getPropertyValue('page'),
    counterContent: getComputedStyle(document.getElementById('counter'), '::before').content});
