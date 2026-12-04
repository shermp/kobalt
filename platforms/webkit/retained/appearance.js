// Restore publisher styles before each full reflow, so responsive CSS is measured
// at the current viewport. Retained page turns never call this helper.
function applyReadingStyles(weight, normalWeight, opticalSize, alignment,
                           paragraphSpacing, paragraphIndent, wordSpacing, darkMode, protectedText,
                           chapterSpacing = false, textColors = false, lightWeights = false) {
    const root = document.documentElement;
    const gate = 'data-kobalt-reading-style';
    const heavy = 'data-kobalt-heavy';
    const prose = 'data-kobalt-prose';
    const paragraph = 'data-kobalt-paragraph';
    const spacing = 'data-kobalt-paragraph-spacing';
    const chapter = 'data-kobalt-chapter-start';
    const light = 'data-kobalt-light';
    const paragraphRules = paragraphSpacing >= 0 || paragraphIndent >= 0;
    const needsBlocks = alignment || paragraphRules || wordSpacing !== 100;
    const axes = '--kobalt-axes';
    const publisher = ['--kobalt-publisher-weight', '--kobalt-publisher-axes',
                       '--kobalt-publisher-optical'];
    root.removeAttribute(gate);
    // Paragraph classification must see publisher backgrounds, including boxes
    // whose paper is hidden by the reading palette.
    applyReadingPalette(false);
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
            for (const [name, value] of entry.paragraphs) {
                if (value === null) entry.node.removeAttribute(name);
                else entry.node.setAttribute(name, value);
            }
        }
    }
    globalThis.kobaltReadingStyles = null;
    if (!weight && !opticalSize && !needsBlocks && !darkMode && !chapterSpacing && !textColors && !lightWeights)
        return;

    const rows = [];
    const nodes = [document.body, ...document.body.querySelectorAll('*')];
    // Complete the style reads before writing markers or custom properties.
    for (const node of nodes) {
        const protectedRoot = node.matches(protectedText);
        const axesEligible = protectedRoot || !node.closest(protectedText);
        if (!axesEligible && !needsBlocks && !darkMode && !chapterSpacing && !textColors)
            continue;
        const style = getComputedStyle(node);
        const row = {node, protectedRoot, axesEligible, align: style.textAlign, weight: style.fontWeight,
                   variations: style.fontVariationSettings,
                   optical: style.getPropertyValue('font-optical-sizing') || 'auto'};
        if (darkMode || textColors) {
            row.ink = style.color;
            row.paperColor = style.backgroundColor;
            row.paperImage = style.backgroundImage;
            row.fill = style.getPropertyValue('-webkit-text-fill-color') || style.color;
        }
        if (chapterSpacing) {
            const breaks = new Set(['page', 'always', 'left', 'right', 'recto', 'verso']);
            let first = node;
            while (first.parentElement && first.parentElement !== document.body
                   && first.parentElement.firstElementChild === first)
                first = first.parentElement;
            const firstHeading = node.matches('h1,h2,h3,h4,h5,h6')
                && document.body.firstElementChild === first;
            const margin = parseFloat(style.marginBlockStart) || 0;
            const padding = parseFloat(style.paddingBlockStart) || 0;
            row.chapter = node !== document.body && (firstHeading || breaks.has(style.breakBefore))
                && style.backgroundImage === 'none'
                && !node.matches('img,svg,picture,figure,object,video,canvas')
                && !node.querySelector('img,svg,picture,figure,object,video,canvas')
                && margin >= 0 && padding >= 0 && (margin > 0 || padding > 0);
        }
        if (paragraphRules) {
            row.fontSize = parseFloat(style.fontSize);
            row.margin = parseFloat(style.marginBlockStart) || 0;
            row.padding = parseFloat(style.paddingBlockStart) || 0;
            row.decorated = ['Top', 'Right', 'Bottom', 'Left'].some(side =>
                style['border' + side + 'Style'] !== 'none' && parseFloat(style['border' + side + 'Width']) > 0);
            row.preformatted = ['pre', 'pre-wrap', 'break-spaces'].includes(style.whiteSpace);
            row.floating = style.cssFloat !== 'none';
            row.background = style.backgroundColor !== 'rgba(0, 0, 0, 0)' && style.backgroundColor !== 'transparent';
        }
        rows.push(row);
    }
    const state = {document, entries: []};
    const blocks = needsBlocks ? readingBlocks(rows, paragraphRules)
        : {prose: new Set(), paragraphs: new Set(), spacing: new Set()};
    // Keep cleanup available even if an unexpected native serialization fails.
    globalThis.kobaltReadingStyles = state;
    const merged = new Map();
    for (const row of rows) {
        const useAxes = (weight || opticalSize) && row.axesEligible;
        const names = useAxes ? (row.protectedRoot ? publisher : [axes]) : [];
        state.entries.push({node: row.node, heavy: row.node.getAttribute(heavy),
                            prose: row.node.getAttribute(prose),
                            paragraphs: [paragraph, spacing, chapter, light].map(name => [name, row.node.getAttribute(name)]),
                            properties: names.map(name => [name,
                                row.node.style.getPropertyValue(name),
                                row.node.style.getPropertyPriority(name)])});
        if (chapterSpacing && row.chapter) row.node.setAttribute(chapter, '1');
        else row.node.removeAttribute(chapter);
        const computedWeight = Number(row.weight) || 400;
        if (lightWeights && !weight && row.axesEligible && !row.protectedRoot && computedWeight < 400)
            row.node.setAttribute(light, '1');
        else row.node.removeAttribute(light);
        if (needsBlocks) {
            if (blocks.prose.has(row.node))
                row.node.setAttribute(prose, '1');
            else
                row.node.removeAttribute(prose);
            for (const [name, selected] of [[paragraph, blocks.paragraphs], [spacing, blocks.spacing]]) {
                if (selected.has(row.node)) row.node.setAttribute(name, '1');
                else row.node.removeAttribute(name);
            }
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
    applyReadingPalette(darkMode, rows, textColors);
}

// Palette-only edits keep the retained layout. Full reflows supply their
// existing publisher-style reads, so dark mode adds no second DOM style scan.
function applyReadingPalette(darkMode, rows, textColors = false) {
    const root = document.documentElement;
    const gate = 'data-kobalt-palette';
    const marker = 'data-kobalt-media';
    const properties = ['--kobalt-media-ink', '--kobalt-media-paper', '--kobalt-media-image', '--kobalt-media-fill'];
    const previous = globalThis.kobaltReadingPalette;
    if (!rows && previous?.document === document && previous.dark === Boolean(darkMode)
        && previous.colors === Boolean(textColors))
        return;
    root.removeAttribute(gate);
    if (previous?.document === document) {
        for (const entry of previous.entries) {
            for (const [name, value, priority] of entry.properties) {
                if (value) entry.node.style.setProperty(name, value, priority);
                else entry.node.style.removeProperty(name);
            }
            if (entry.marker === null) entry.node.removeAttribute(marker);
            else entry.node.setAttribute(marker, entry.marker);
        }
    }
    const state = {document, dark: Boolean(darkMode), colors: Boolean(textColors), entries: []};
    globalThis.kobaltReadingPalette = state;
    if (!darkMode && !textColors) return;
    if (!rows) {
        rows = [document.body, ...document.body.querySelectorAll('*')].map(node => {
            const style = getComputedStyle(node);
            return {node, ink: style.color, paperColor: style.backgroundColor, paperImage: style.backgroundImage,
                fill: style.getPropertyValue('-webkit-text-fill-color') || style.color};
        });
    }
    const transparent = value => !value || value === 'transparent' || value === 'rgba(0, 0, 0, 0)';
    const rootPaper = getComputedStyle(root).backgroundColor;
    const byNode = new Map();
    const mediaTags = new Set(['img', 'svg', 'picture', 'video', 'canvas', 'object', 'embed']);
    const media = [];
    for (const row of rows) {
        const parent = byNode.get(row.node.parentElement);
        row.paper = transparent(row.paperColor) ? parent?.paper || rootPaper : row.paperColor;
        byNode.set(row.node, row);
        if (mediaTags.has(row.node.localName) || (row.paperImage && row.paperImage !== 'none'))
            media.push(row);
    }
    // Preserve graphics' source colors and give transparent graphics their
    // publisher paper. Native CSS performs the compositing; pixels are not inverted.
    for (const row of media) {
        state.entries.push({node: row.node, marker: row.node.getAttribute(marker),
            properties: properties.map(name => [name, row.node.style.getPropertyValue(name), row.node.style.getPropertyPriority(name)])});
        [row.ink, row.paper || 'white', row.paperImage || 'none', row.fill || row.ink].forEach((value, index) =>
            row.node.style.setProperty(properties[index], value, 'important'));
        row.node.setAttribute(marker, '1');
    }
    root.setAttribute(gate, '');
}

// Match Blaze's prose scope using native computed alignment. Mark only leaf
// text blocks; changing a container could move a protected descendant as well.
// The reads above and the two linear passes avoid repeated subtree text scans.
function readingBlocks(rows, paragraphRules) {
    const blocks = new Set(['body', 'p', 'li', 'dt', 'dd', 'blockquote', 'div', 'section', 'article']);
    const protectedTags = new Set(['h1', 'h2', 'h3', 'h4', 'h5', 'h6', 'header', 'figure',
        'figcaption', 'caption', 'table', 'img', 'image', 'svg', 'picture', 'object',
        'video', 'audio', 'canvas', 'iframe', 'pre', 'code', 'kbd', 'samp', 'math',
        'head', 'style', 'script']);
    const headingClass = /(?:^|[\s_-])(?:title|subtitle|heading)(?:$|[\s_-])/i;
    const headingTypes = new Set(['title', 'subtitle', 'fulltitle', 'covertitle', 'halftitle', 'titlepage']);
    const specialTags = new Set(['blockquote', 'ul', 'ol', 'dl', 'aside', 'address']);
    const specialClass = /(?:^|[\s_-])(?:verse|poem|poetry|stanza|caption|epigraph|dedication|footnote|endnote)(?:$|[\s_-])/i;
    const byNode = new Map();
    for (const row of rows) {
        const node = row.node;
        const type = node.getAttributeNS('http://www.idpf.org/2007/ops', 'type')
            || node.getAttribute('epub:type') || node.getAttribute('type') || '';
        row.parent = byNode.get(node.parentElement);
        row.block = blocks.has(node.localName);
        row.paragraph = node.localName === 'p';
        row.blocked = Boolean(row.parent?.blocked) || protectedTags.has(node.localName)
            || row.align === 'center' || row.align === '-webkit-center'
            || (node.getAttribute('role') || '').split(/\s+/).includes('heading')
            || type.split(/\s+/).some(token => headingTypes.has(token))
            || headingClass.test(node.getAttribute('class') || '');
        row.paragraphBlocked = Boolean(row.parent?.paragraphBlocked) || row.blocked
            || specialTags.has(node.localName) || specialClass.test(node.getAttribute('class') || '')
            || specialClass.test(type) || row.preformatted || row.floating || row.decorated
            || (row.paragraph && row.background);
        const sceneName = row.paragraph ? /(?:^|[\s_-])(?:scene|break|separator)(?:$|[\s_-])/i
            : /(?:^|[\s_-])(?:break|separator)(?:$|[\s_-])/i;
        row.sceneBreak = Boolean(row.parent?.sceneBreak) || (row.block && [
            node.getAttribute('class') || '', type, node.getAttribute('role') || ''
        ].some(value => sceneName.test(value)));
        row.words = Array.from(node.childNodes).some(child =>
            child.nodeType === Node.TEXT_NODE && child.textContent.trim());
        row.protectedChild = false;
        row.blockChild = false;
        byNode.set(node, row);
    }
    const prose = new Set();
    const paragraphs = new Set(), spacing = new Set();
    for (let i = rows.length - 1; i >= 0; --i) {
        const row = rows[i];
        if (row.block && row.words && !row.blocked && !row.protectedChild && !row.blockChild)
            prose.add(row.node);
        row.paragraphEligible = paragraphRules && row.paragraph && row.words
            && !row.paragraphBlocked && !row.protectedChild && !row.blockChild;
        if (row.paragraphEligible) paragraphs.add(row.node);
        if (row.parent) {
            row.parent.words ||= row.words;
            row.parent.protectedChild ||= row.blocked || row.protectedChild;
            row.parent.blockChild ||= row.block || row.blockChild;
        }
    }
    // Repeated publisher leading is ordinary paragraph spacing. Preserve an
    // isolated larger margin or padding and named scene breaks.
    for (const row of rows) {
        if (!row.paragraphEligible || row.sceneBreak) continue;
        let previous = byNode.get(row.node.previousElementSibling);
        if (!previous?.paragraphEligible) previous = null;
        let next = byNode.get(row.node.nextElementSibling);
        if (!next?.paragraph) next = null;
        const repeats = neighbor => neighbor && row.margin === neighbor.margin && row.padding === neighbor.padding;
        const larger = key => {
            if (row[key] <= 0) return false;
            if (previous && next) return row[key] > previous[key] && row[key] > next[key];
            const neighbor = previous || next;
            return neighbor && row[key] > neighbor[key] + row.fontSize;
        };
        if (repeats(previous) || repeats(next) || !(larger('margin') || larger('padding')))
            spacing.add(row.node);
    }
    return {prose, paragraphs, spacing};
}
