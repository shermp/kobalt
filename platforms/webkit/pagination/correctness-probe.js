const tick = () => new Promise(requestAnimationFrame);
const settle = async () => { document.body.getBoundingClientRect(); await tick(); await tick(); };
const deadline = performance.now() + 3000;
while (innerWidth !== width || innerHeight !== height) {
    if (performance.now() > deadline) throw Error('Correctness viewport did not settle');
    await tick();
}
const root = document.documentElement, body = document.body;
const backwards = direction === 'rtl' || direction === 'vertical-rl';
const vertical = direction.startsWith('vertical');
const sign = backwards ? -1 : 1;
scrollTo(0, 0); globalThis.correctnessTail?.remove();
root.style.setProperty('--length', length + 'px');
root.style.setProperty('--gap', gap + 'px');
root.style.setProperty('--writing', vertical ? direction : 'horizontal-tb');
root.style.setProperty('--direction', direction === 'rtl' ? 'rtl' : 'ltr');
const font = step === 7 ? 26 : 20;
root.style.setProperty('--pag3-font', font + 'px');
const anchor = id => `<a id="${id}" href="#${id}">Anchorword</a>`;
const prelude = size => `<div style="block-size:${size}px">${anchor('start')}</div>`;
const blocks = Array.from({length:18}, (_,i) => `<p id="p${i}">${anchor('a'+i)} ` + 'A reading passage survives pagination and reflow. '.repeat(7) + '</p>').join('');
const cases = {
    'before-page': prelude(100) + `<p style="break-before:page">${anchor('probe')}</p>`,
    'after-page': `<div style="block-size:100px;break-after:page">${anchor('start')}</div><p>${anchor('probe')}</p>`,
    'before-column': prelude(100) + `<p style="break-before:column">${anchor('probe')}</p>`,
    'after-column': `<div style="block-size:100px;break-after:column">${anchor('start')}</div><p>${anchor('probe')}</p>`,
    'legacy-after': `<div style="block-size:100px;page-break-after:always">${anchor('start')}</div><p>${anchor('probe')}</p>`,
    'legacy-inside': prelude(400) + `<div style="page-break-inside:avoid"><div style="block-size:150px">${anchor('probe')}</div><div style="block-size:150px">${anchor('inside-end')}</div></div>`,
    'widows-last': prelude(480) + `<p style="widows:3;orphans:3">${anchor('probe')}<br/>line two<br/>line three<br/>line four<br/>line five<br/>line six<br/>line seven</p>`,
    'legacy': prelude(100) + `<p style="page-break-before:always">${anchor('probe')}</p>`,
    'inside': prelude(400) + `<div style="break-inside:avoid"><div style="block-size:150px">${anchor('probe')}</div><div style="block-size:150px">${anchor('inside-end')}</div></div>`,
    'inside-page': prelude(400) + `<div style="break-inside:avoid-page"><div style="block-size:150px">${anchor('probe')}</div><div style="block-size:150px">${anchor('inside-end')}</div></div>`,
    'widows': prelude(552) + `<p style="widows:3;orphans:3">${anchor('probe')}<br/>line two<br/>line three<br/>line four<br/>line five<br/>line six<br/>line seven</p>`,
    'left-right': prelude(100) + `<p style="break-before:left">${anchor('left')}</p><p style="break-before:right">${anchor('right')}</p>`,
    'nested': `<div id="nested" style="column-count:2;column-gap:17px;height:320px">${blocks}</div><p>${anchor('probe')}</p>`,
    'image': `<p>${anchor('start')}</p><img id="large" width="1600" height="1600" src="kobalt-epub://pag3/large.svg"/><p>${anchor('probe')}</p>`,
    'svg': `<svg xmlns="http://www.w3.org/2000/svg" id="large" width="1600" height="1600" viewBox="0 0 1600 1600"><rect width="1600" height="1600" fill="gray"/></svg><p>${anchor('probe')}</p>`,
    'table': `<table id="table">${Array.from({length:28},(_,i)=>`<tr><td style="height:48px">${anchor('row'+i)}</td><td>Cell ${i}</td></tr>`).join('')}</table><p>${anchor('probe')}</p>`,
    'fixed': `<div id="fixed" style="position:fixed;left:11px;top:43px">Fixed marker</div>${blocks}`,
    'positioned': `${prelude(100)}<p>${anchor('probe')}</p><div id="overflow" style="position:absolute;left:2537px;top:0;width:100px;height:40px">Visual overflow</div>`,
    'positioned-partial': prelude(600) + prelude(600).replaceAll('start','middle') + `<p>${anchor('probe')} Genuine final leaf.</p><div id="overflow" style="position:absolute;left:2537px;top:0;width:100px;height:40px">Visual overflow</div>`,
    'partial': prelude(600) + prelude(600).replaceAll('start','middle') + `<p>${anchor('probe')} Genuine short final leaf.</p>`,
    'page-style': `<style>@page {size:200px 300px;margin:71px} @page :left {margin-left:97px} @page :right {margin-right:89px}</style>${prelude(100)}<p>${anchor('probe')}</p>`,
    'flow': blocks,
};
if (!cases[fixture]) throw Error('Unknown correctness fixture: ' + fixture);
if (!globalThis.correctnessBuilt) {
    body.innerHTML = cases[fixture];
    const sheet = document.createElement('style');
    sheet.textContent = 'section {break-inside:auto!important} p {margin:0;line-height:24px} html {background:white!important} body {line-height:24px!important}';
    document.head.append(sheet);
    const image = document.getElementById('large');
    if (image?.localName === 'img') image.src = 'kobalt-epub://pag3/large.svg';
    globalThis.correctnessBuilt = true;
}
await document.fonts.ready;
await Promise.allSettled(Array.from(document.images, image => image.decode()));
await settle();
const stride = length + gap, spreadStride = leaves * stride;
const absolute = r => backwards ? width - r.right - scrollX : r.left + scrollX;
const rects = element => Array.from(element.getClientRects(), r => [r.x, r.y, r.width, r.height]);
const marker = id => {
    const element = document.getElementById(id);
    if (!element) return null;
    const r = element.getBoundingClientRect();
    return {page:Math.floor((absolute(r) + .1) / stride), rect:[r.x,r.y,r.width,r.height]};
};
const markers = Object.fromEntries(Array.from(body.querySelectorAll('[id]'), e => [e.id, marker(e.id)]));
const textFragments = [], normalFragments = [];
const walker = document.createTreeWalker(body, NodeFilter.SHOW_TEXT);
const range = document.createRange();
while (walker.nextNode()) {
    const node = walker.currentNode;
    if (!node.data.trim() || node.parentElement.closest('style')) continue;
    range.selectNodeContents(node);
    for (const r of range.getClientRects()) if (r.width > 0 && r.height > 0) {
        const fragment = {page:Math.floor((absolute(r)+.1)/stride), rect:[r.x,r.y,r.width,r.height]};
        textFragments.push(fragment);
        let positioned = false;
        for (let e=node.parentElement;e&&e!==body;e=e.parentElement)
            if (['fixed','absolute'].includes(getComputedStyle(e).position)) positioned=true;
        if (!positioned) normalFragments.push(fragment);
    }
}
const pages = Math.max(1, ...normalFragments.map(r => r.page + 1));
const rawExtent = root.scrollWidth;
const go = async page => {scrollTo(sign * page * stride, 0); await settle();};
await go(pages-1);
const unpaddedFinal = scrollX;
scrollTo(0, 0);
if (pages > 1) {
    const tail = document.createElement('div');
    const lastSpread = Math.floor((pages-1)/leaves);
    const required = lastSpread * spreadStride + width;
    tail.style.cssText=`position:absolute;visibility:hidden;pointer-events:none;${backwards?'right':'left'}:${required-1}px;top:0;width:1px;height:1px`;
    root.append(tail); globalThis.correctnessTail=tail;
}
await settle();
let restored=null;
if (globalThis.correctnessAnchor) {
    const a=globalThis.correctnessAnchor, found=resolveSource(a[0],a[1],a[2]);
    if(found&&!found[2]) {
        let r=positionRect(found[0],found[1],a[2]);
        await go(Math.floor(absolute(r)/spreadStride)*leaves);
        r=positionRect(found[0],found[1],a[2]);
        restored=r.right>0&&r.left<width&&r.bottom>0&&r.top<height;
    } else restored=false;
}
const samples=[];
const lastSpreadPage=Math.floor((pages-1)/leaves)*leaves;
const middlePage=Math.min(leaves,lastSpreadPage);
for(const page of [...new Set([0, middlePage, lastSpreadPage])]) {
    await go(page);
    const first=visibleSource(width,height);
    if(page===middlePage&&first[1]>=0) globalThis.correctnessAnchor=first;
    samples.push({page,requested:sign*page*stride,actual:scrollX,first,links:visibleLinks(width,height),fixed:document.getElementById('fixed')?rects(document.getElementById('fixed')):null});
}
await go(0);
return JSON.stringify({fixture,direction,step,font,leaves,length,gap,viewport:[width,height],stride,pages,rawExtent,
    extent:root.scrollWidth,unpaddedFinal,restored,markers,textFragments,normalFragments,samples,
    large:document.getElementById('large')?rects(document.getElementById('large')):null,
    image:document.images.length ? [document.images[0].complete,document.images[0].naturalWidth,document.images[0].naturalHeight] : null,
    computedFont:getComputedStyle(body).fontSize,
    widowStyles:Array.from(body.querySelectorAll('p[style*=widows]'), p => [getComputedStyle(p).widows,getComputedStyle(p).orphans]),
    paged:matchMedia('(overflow-block:paged)').matches});
