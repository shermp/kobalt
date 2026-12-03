// Restore publisher styles before each full reflow, so responsive CSS is measured
// at the current viewport. Retained page turns never call this helper.
function applyReadingAxes(weight, normalWeight, opticalSize, protectedText) {
    const root = document.documentElement;
    const gate = 'data-kobalt-axes';
    const heavy = 'data-kobalt-heavy';
    const axes = '--kobalt-axes';
    const publisher = ['--kobalt-publisher-weight', '--kobalt-publisher-axes',
                       '--kobalt-publisher-optical'];
    root.removeAttribute(gate);
    const previous = globalThis.kobaltReadingAxes;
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
        }
    }
    globalThis.kobaltReadingAxes = null;
    if (!weight && !opticalSize)
        return;

    const rows = [];
    const nodes = [document.body, ...document.body.querySelectorAll('*')];
    // Complete the style reads before writing markers or custom properties.
    for (const node of nodes) {
        const protectedRoot = node.matches(protectedText);
        if (!protectedRoot && node.closest(protectedText))
            continue;
        const style = getComputedStyle(node);
        rows.push({node, protectedRoot, weight: style.fontWeight,
                   variations: style.fontVariationSettings,
                   optical: style.getPropertyValue('font-optical-sizing') || 'auto'});
    }
    const state = {document, entries: []};
    // Keep cleanup available even if an unexpected native serialization fails.
    globalThis.kobaltReadingAxes = state;
    const merged = new Map();
    for (const row of rows) {
        const names = row.protectedRoot ? publisher : [axes];
        state.entries.push({node: row.node, heavy: row.node.getAttribute(heavy),
                            properties: names.map(name => [name,
                                row.node.style.getPropertyValue(name),
                                row.node.style.getPropertyPriority(name)])});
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
