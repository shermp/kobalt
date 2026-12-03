// Restore publisher styles before each full reflow, so responsive CSS is measured
// at the current viewport. Retained page turns never call this helper.
function applyReadingStyles(weight, normalWeight, opticalSize, alignment, protectedText) {
    const root = document.documentElement;
    const gate = 'data-kobalt-reading-style';
    const heavy = 'data-kobalt-heavy';
    const prose = 'data-kobalt-align';
    const axes = '--kobalt-axes';
    const publisher = ['--kobalt-publisher-weight', '--kobalt-publisher-axes',
                       '--kobalt-publisher-optical'];
    root.removeAttribute(gate);
    const previous = globalThis.kobaltReadingStyles;
    if (previous?.document === document) {
        for (const entry of previous.entries) {
            for (const [name, value, priority] of entry.properties) {
                if (value)
                    entry.node.style.setProperty(name, value, priority);
                else
                    entry.node.style.removeProperty(name);
            }
            if (entry.heavy === null)
                entry.node.removeAttribute(heavy);
            else
                entry.node.setAttribute(heavy, entry.heavy);
            if (entry.prose === null)
                entry.node.removeAttribute(prose);
            else
                entry.node.setAttribute(prose, entry.prose);
        }
    }
    globalThis.kobaltReadingStyles = null;
    if (!weight && !opticalSize && !alignment)
        return;

    const rows = [];
    const nodes = [document.body, ...document.body.querySelectorAll('*')];
    // Complete the style reads before writing markers or custom properties.
    for (const node of nodes) {
        const protectedRoot = node.matches(protectedText);
        const axesEligible = protectedRoot || !node.closest(protectedText);
        if (!axesEligible && !alignment)
            continue;
        const style = getComputedStyle(node);
        rows.push({node, protectedRoot, axesEligible, align: style.textAlign, weight: style.fontWeight,
                   variations: style.fontVariationSettings,
                   optical: style.getPropertyValue('font-optical-sizing') || 'auto'});
    }
    const state = {document, entries: []};
    const proseNodes = alignment ? readingProse(rows) : new Set();
    // Keep cleanup available even if an unexpected native serialization fails.
    globalThis.kobaltReadingStyles = state;
    const merged = new Map();
    for (const row of rows) {
        const useAxes = (weight || opticalSize) && row.axesEligible;
        const names = useAxes ? (row.protectedRoot ? publisher : [axes]) : [];
        state.entries.push({node: row.node, heavy: row.node.getAttribute(heavy),
                            prose: row.node.getAttribute(prose),
                            properties: names.map(name => [name,
                                row.node.style.getPropertyValue(name),
                                row.node.style.getPropertyPriority(name)])});
        if (alignment) {
            if (proseNodes.has(row.node))
                row.node.setAttribute(prose, '1');
            else
                row.node.removeAttribute(prose);
        }
        if (!useAxes)
            continue;
        if (row.protectedRoot) {
            [row.weight, row.variations, row.optical].forEach((value, index) =>
                row.node.style.setProperty(publisher[index], value, 'important'));
            continue;
        }
        let variation = merged.get(row.variations);
        if (!variation) {
            const items = row.variations === 'normal' ? [] :
                row.variations.match(/"(?:\\.|[^"\\])*"\s+[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:e[+-]?\d+)?/gi);
            if (!items)
                throw new Error('Unsupported native font variation serialization');
            const wght = items.filter(item => /^"wght"\s/.test(item));
            const publisherWeight = wght.length ? Number(wght.at(-1).slice(6)) : 0;
            const kept = items.filter(item =>
                !(opticalSize && /^"opsz"\s/.test(item)) &&
                !(weight && publisherWeight <= normalWeight && /^"wght"\s/.test(item)));
            if (opticalSize)
                kept.push('"opsz" ' + opticalSize);
            variation = {value: kept.join(', ') || 'normal', publisherWeight};
            merged.set(row.variations, variation);
        }
        const publisherWeight = row.weight === 'bold' ? 700 : Number(row.weight) || 400;
        if (publisherWeight > 400 || (weight && variation.publisherWeight > normalWeight))
            row.node.setAttribute(heavy, '');
        else
            row.node.removeAttribute(heavy);
        row.node.style.setProperty(axes, variation.value, 'important');
    }
    root.setAttribute(gate, '');
}

// Match Blaze's prose scope using native computed alignment. Mark only leaf
// text blocks; changing a container could move a protected descendant as well.
// The reads above and the two linear passes avoid repeated subtree text scans.
function readingProse(rows) {
    const blocks = new Set(['body', 'p', 'li', 'dt', 'dd', 'blockquote', 'div', 'section', 'article']);
    const protectedTags = new Set(['h1', 'h2', 'h3', 'h4', 'h5', 'h6', 'header', 'figure',
        'figcaption', 'caption', 'table', 'img', 'image', 'svg', 'picture', 'object',
        'video', 'audio', 'canvas', 'iframe', 'pre', 'code', 'kbd', 'samp', 'math',
        'head', 'style', 'script']);
    const headingClass = /(?:^|[\s_-])(?:title|subtitle|heading)(?:$|[\s_-])/i;
    const headingTypes = new Set(['title', 'subtitle', 'fulltitle', 'covertitle', 'halftitle', 'titlepage']);
    const byNode = new Map();
    for (const row of rows) {
        const node = row.node;
        const type = node.getAttributeNS('http://www.idpf.org/2007/ops', 'type')
            || node.getAttribute('epub:type') || node.getAttribute('type') || '';
        row.parent = byNode.get(node.parentElement);
        row.block = blocks.has(node.localName);
        row.blocked = Boolean(row.parent?.blocked) || protectedTags.has(node.localName)
            || row.align === 'center' || row.align === '-webkit-center'
            || (node.getAttribute('role') || '').split(/\s+/).includes('heading')
            || type.split(/\s+/).some(token => headingTypes.has(token))
            || headingClass.test(node.getAttribute('class') || '');
        row.words = Array.from(node.childNodes).some(child =>
            child.nodeType === Node.TEXT_NODE && child.textContent.trim());
        row.protectedChild = false;
        row.blockChild = false;
        byNode.set(node, row);
    }
    const prose = new Set();
    for (let i = rows.length - 1; i >= 0; --i) {
        const row = rows[i];
        if (row.block && row.words && !row.blocked && !row.protectedChild && !row.blockChild)
            prose.add(row.node);
        if (row.parent) {
            row.parent.words ||= row.words;
            row.parent.protectedChild ||= row.blocked || row.protectedChild;
            row.parent.blockChild ||= row.block || row.blockChild;
        }
    }
    return prose;
}
