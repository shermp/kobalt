const tick = () => new Promise(requestAnimationFrame);
const settle = async () => { document.body.getBoundingClientRect(); await tick(); await tick(); };
const deadline = performance.now() + 3000;
while (innerWidth !== width || innerHeight !== height) {
    if (performance.now() > deadline) throw Error('Spread viewport did not settle');
    await tick();
}
await settle(); // Flush the native configuration before changing the fixture.
const root = document.documentElement, body = document.body;
const vertical = direction.startsWith('vertical');
const backwards = direction === 'rtl' || direction === 'vertical-rl';
const sign = backwards ? -1 : 1;
scrollTo(0, 0);
globalThis.spreadTail?.remove();
root.style.setProperty('--length', length + 'px');
root.style.setProperty('--gap', gap + 'px');
root.style.setProperty('--writing', vertical ? direction : 'horizontal-tb');
root.style.setProperty('--direction', direction === 'rtl' ? 'rtl' : 'ltr');
// Chapter starts always start a new spread; the second fixture has fewer leaves.
if (!globalThis.spreadBuilt || step === 9) {
    globalThis.spreadBuilt = true;
    body.replaceChildren();
    const count = step === 9 ? 5 : 9;
    for (let i = 0; i < count; ++i) {
        const section = document.createElement('section');
        section.innerHTML = `<a href="#leaf${i}" id="leaf${i}">Anchorword</a> page ${i} ` +
            (fixture === 'flow' ? 'Text flowing through the spread keeps its source position. '.repeat(45) : '');
        body.append(section);
    }
    if (step === 9) globalThis.spreadAnchor = null;
}
for (const section of body.children) {
    section.style.blockSize = fixture === 'fixed' ? (vertical ? length : height) + 'px' : 'auto';
    section.style.breakInside = fixture === 'fixed' ? 'avoid' : 'auto';
}
if (reattach) {
    const children = Array.from(body.childNodes);
    body.replaceChildren(); await settle();
    body.append(...children);
}
await document.fonts.ready; await settle();
const stride = length + gap, spreadStride = leaves * stride;
const absolute = rect => backwards ? width - rect.right - scrollX : rect.left + scrollX;
const range = document.createRange();
range.selectNodeContents(body);
const fragments = Array.from(range.getClientRects()).filter(r => r.width > 0 && r.height > 0);
// DOM-fragment estimate excludes the application tail and unused final leaf.
// Element boxes can contribute overflow; fixed-leaf coverage is verified separately.
const logicalPages = Math.max(1, ...fragments.map(r => Math.floor((absolute(r) + .1) / stride) + 1));
const spreads = Math.ceil(logicalPages / leaves);
const rawExtent = root.scrollWidth;
const go = async n => { scrollTo(sign * n * spreadStride, 0); await settle(); };
await go(spreads - 1);
const unpaddedFinal = scrollX;
scrollTo(0, 0);
// Align whole final spreads, including a genuinely missing last leaf.
const required = (spreads - 1) * spreadStride + width;
if (spreads > 1) {
    const tail = document.createElement('div');
    tail.style.cssText = `position:absolute;visibility:hidden;pointer-events:none;${backwards ? 'right' : 'left'}:${required - 1}px;top:0;width:1px;height:1px`;
    root.append(tail); globalThis.spreadTail = tail;
}
await settle();
let restored = null;
if (globalThis.spreadAnchor) {
    const a = globalThis.spreadAnchor, resolved = resolveSource(a[0], a[1], a[2]);
    if (resolved && !resolved[2]) {
        let r = positionRect(resolved[0], resolved[1], a[2]);
        await go(Math.floor(absolute(r) / spreadStride));
        r = positionRect(resolved[0], resolved[1], a[2]);
        restored = r.right > 0 && r.left < width && r.bottom > 0 && r.top < height;
    } else restored = false;
}
const encode = a => [a[0].join(','), a[1], a[2]];
const samples = [];
for (const spread of [...Array(spreads).keys(), ...Array.from({length:spreads}, (_, i) => spreads - 1 - i)]) {
    await go(spread);
    const links = visibleLinks(width, height);
    const hits = links.map(a => wordAtPoint(a[1] + a[3]/2, a[2] + a[4]/2));
    const selections = hits.map(h => h ? rangeRects(encode(h[1]), encode(h[2])) : null);
    let across = null;
    const valid = hits.filter(Boolean);
    if (valid.length > 1) across = rangeRects(encode(valid[0][1]), encode(valid.at(-1)[2]));
    const first = visibleSource(width, height);
    if (step !== 9 && spread === Math.min(1, spreads - 1) && first[1] >= 0)
        globalThis.spreadAnchor = first;
    samples.push({spread, requested:sign * spread * spreadStride, actual:scrollX, links, hits, selections, across, first});
}
if (captureFinal) await go(spreads - 1);
return JSON.stringify({direction, fixture, control, automatic, viewport:[width,height], leaves, length, gap,
    stride, spreadStride, logicalPages, spreads, rawExtent, extent:root.scrollWidth, unpaddedFinal,
    restored, samples, bodyColumns:[getComputedStyle(body).columnWidth,getComputedStyle(body).columnGap]});
