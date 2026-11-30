const tick = () => new Promise(requestAnimationFrame);
const settle = async () => { document.body.getBoundingClientRect(); await tick(); await tick(); };
const deadline = performance.now() + 3000;
while (innerWidth !== targetWidth || innerHeight !== targetHeight) {
    if (performance.now() > deadline) throw new Error('Margin viewport did not settle');
    await tick();
}
const root = document.documentElement, body = document.body;
const viewport = strategy === 'viewport';
const margins = [marginTop, marginRight, marginBottom, marginLeft];
const content = viewport ? [0, 0, innerWidth, innerHeight]
    : [marginLeft, marginTop, bodyWidth - marginLeft - marginRight, bodyHeight - marginTop - marginBottom];
scrollTo(0, 0);
globalThis.pag32Tail?.remove();
for (const [key, value] of Object.entries({top: marginTop, right: marginRight, bottom: marginBottom, left: marginLeft}))
    root.style.setProperty('--pag3-' + key, value + 'px');
root.style.setProperty('--reader-font-size', caseIndex === 5 ? '30px' : '24px');
root.style.setProperty('--pag3-paper', caseIndex === 6 ? 'black' : 'white');
root.style.setProperty('--pag3-ink', caseIndex === 6 ? 'white' : 'black');
let overflow = document.getElementById('positioned-overflow');
if (caseIndex === 7) {
    if (!overflow) { overflow = document.createElement('div'); overflow.id = 'positioned-overflow'; body.append(overflow); }
    overflow.style.cssText = `position:absolute;left:${innerWidth * 17 + 137}px;top:3px;width:1px;height:1px;background:red`;
} else overflow?.remove();
if (strategy === 'page') {
    let style = document.getElementById('pag32-page');
    if (!style) { style = document.createElement('style'); style.id = 'pag32-page'; document.head.append(style); }
    style.textContent = `@page { margin: ${marginTop}px ${marginRight}px ${marginBottom}px ${marginLeft}px; }`;
}
await document.fonts.ready;
await settle();
const extentBeforePadding = root.scrollWidth;
const stride = innerWidth;
const pages = Math.max(1, Math.ceil(extentBeforePadding / stride));
if (pages > 1 && extentBeforePadding < pages * stride) {
    const tail = document.createElement('div');
    tail.style.cssText = `position:absolute;visibility:hidden;pointer-events:none;left:${pages * stride - 1}px;top:0;width:1px;height:1px`;
    root.append(tail); globalThis.pag32Tail = tail;
}
await settle();
let restored = null;
if (globalThis.pag32Anchor) {
    const a = globalThis.pag32Anchor;
    const found = resolveSource(a[0], a[1], a[2]);
    if (found && !found[2]) {
        let rect = positionRect(found[0], found[1], a[2]);
        scrollTo(Math.floor((rect.left + scrollX) / stride) * stride, 0);
        await settle();
        rect = positionRect(found[0], found[1], a[2]);
        restored = rect && rect.right > 0 && rect.left < innerWidth && rect.bottom > 0 && rect.top < innerHeight;
    } else restored = false;
}
const page = capture === 0 ? 0 : capture === 1 ? Math.min(1, pages - 1) : pages - 1;
scrollTo(page * stride, 0);
await settle();
const first = visibleSource(innerWidth, innerHeight);
if (capture === 1 && first[1] >= 0) globalThis.pag32Anchor = first;
const textRects = [];
const walker = document.createTreeWalker(body, NodeFilter.SHOW_TEXT);
const range = document.createRange();
while (walker.nextNode()) {
    if (!walker.currentNode.data.trim()) continue;
    range.selectNodeContents(walker.currentNode);
    for (const rect of range.getClientRects()) {
        if (rect.width > 0 && rect.height > 0 && rect.right > 0 && rect.left < innerWidth && rect.bottom > 0 && rect.top < innerHeight)
            textRects.push([Math.max(0, rect.left), Math.max(0, rect.top), Math.min(innerWidth, rect.right), Math.min(innerHeight, rect.bottom)]);
    }
}
const links = Array.from(document.querySelectorAll('a'), a => Array.from(a.getClientRects())).flat()
    .filter(r => r.width > 0 && r.height > 0 && r.left >= 0 && r.right <= innerWidth && r.top >= 0 && r.bottom <= innerHeight);
const hit = links.length ? wordAtPoint(links[0].left + links[0].width / 2, links[0].top + links[0].height / 2) : null;
const encoded = location => [location[0].join(','), location[1], location[2]];
const selection = hit ? rangeRects(encoded(hit[1]), encoded(hit[2])) : null;
const unit = document.getElementById('viewport-unit').getBoundingClientRect();
const style = getComputedStyle(body);
return JSON.stringify({strategy, margins, content, page, pages, requested: page * stride, actual: scrollX,
    viewport: [innerWidth, innerHeight], body: [bodyWidth, bodyHeight], extentBeforePadding,
    extent: root.scrollWidth, restored, first, textRects, hit, selection,
    bodyMargin: style.margin, bodyPadding: style.padding, clone: style.webkitBoxDecorationBreak,
    unit: [unit.width, unit.height], background: getComputedStyle(root).backgroundColor,
    paged: matchMedia('(overflow-block: paged)').matches,
    pixelBytes: innerWidth * innerHeight * 4});
