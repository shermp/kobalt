// DOM-only helpers, evaluated in the isolated renderer script world.
// Keep this list identical to Blaze locationUncounted().
const uncounted = character => /[ \t\n\r\f\u00ad\u200b\u2060\ufeff]/u.test(character);
const maxPath = 128;
const maxText = 2 * 1024 * 1024;

function elementPath(element) {
    const path = [];
    while (element && element !== document.body) {
        const parent = element.parentElement;
        if (!parent || path.length === maxPath)
            return null;
        const index = Array.prototype.indexOf.call(parent.children, element);
        if (index < 0)
            return null;
        path.push(index);
        element = parent;
    }
    return element ? path.reverse() : null;
}

function sourceText(element) {
    return document.createTreeWalker(element, NodeFilter.SHOW_TEXT);
}

// Source units are counted text codepoints plus atomic graphics. They never
// depend on font metrics, visibility, columns or the viewport. Reader styles
// change attributes only, so this bounded index survives appearance reflows.
function countedLength(text) {
    const kept = text.replace(/[ \t\n\r\f\u00ad\u200b\u2060\ufeff]/g, '');
    return kept.length - (kept.match(/[\ud800-\udbff][\udc00-\udfff]/g)?.length || 0);
}

function sourceTextMeasure(text) {
    if (text.length <= 8192) return {count: countedLength(text), checkpoints: null};
    const checkpoints = [{offset: 0, count: 0}];
    let offset = 0, count = 0;
    while (offset < text.length) {
        let end = Math.min(text.length, offset + 4096);
        if (end < text.length && /[\udc00-\udfff]/.test(text[end])
            && /[\ud800-\udbff]/.test(text[end - 1])) --end;
        count += countedLength(text.slice(offset, end));
        offset = end;
        if (offset < text.length) checkpoints.push({offset, count});
    }
    return {count, checkpoints};
}

function sourceCheckpoint(points, property, value) {
    if (!points) return {offset: 0, count: 0};
    let first = 0, last = points.length;
    while (first < last) {
        const mid = (first + last) >>> 1;
        if (points[mid][property] <= value) first = mid + 1;
        else last = mid;
    }
    return points[Math.max(0, first - 1)];
}

function sourceUnitIndex() {
    const previous = globalThis.kobaltSourceUnits;
    if (previous?.document === document)
        return previous.index;
    const holder = {document, index: null};
    globalThis.kobaltSourceUnits = holder;
    window.addEventListener('pagehide', () => {
        holder.index = null;
        if (globalThis.kobaltSourceUnits === holder) globalThis.kobaltSourceUnits = null;
    }, {once: true});
    const media = 'img,svg,math,object,video,audio,canvas';
    const blocked = 'script,style,' + media;
    const walker = document.createTreeWalker(document.body,
        NodeFilter.SHOW_ELEMENT | NodeFilter.SHOW_TEXT, {
            acceptNode(node) {
                if (node.parentElement?.closest(blocked)) return NodeFilter.FILTER_REJECT;
                if (node.nodeType === Node.ELEMENT_NODE) {
                    if (node.matches('script,style')) return NodeFilter.FILTER_REJECT;
                    return node.matches(media) ? NodeFilter.FILTER_ACCEPT : NodeFilter.FILTER_SKIP;
                }
                return NodeFilter.FILTER_ACCEPT;
            }
        });
    const units = [], starts = new WeakMap();
    let total = 0, visited = 0, textUnits = 0;
    for (let node; (node = walker.nextNode());) {
        if (++visited > 65536) return null;
        const graphic = node.nodeType === Node.ELEMENT_NODE;
        if (!graphic && (textUnits += node.length) > maxText) return null;
        const measured = graphic ? {count: 1, checkpoints: null} : sourceTextMeasure(node.data);
        const count = measured.count;
        if (!count) continue;
        if (total + count > maxText) return null;
        const unit = {node, start: total, end: total + count, graphic, checkpoints: measured.checkpoints};
        starts.set(node, unit);
        units.push(unit);
        total += count;
    }
    if (!total) return null;
    holder.index = {units, graphics: units.filter(unit => unit.graphic), starts, total, media, elements: new WeakMap(), offsetNodes: 0};
    return holder.index;
}

function sourceExtent(anchor) {
    const index = sourceUnitIndex();
    if (!index || !anchor || anchor[3] === 2) return [];
    let element = document.body;
    for (const child of anchor[0]) {
        if (!element || child < 0 || child >= element.children.length) return [];
        element = element.children[child];
    }
    const graphic = element.closest(index.media);
    if (graphic && index.starts.has(graphic)) return [index.starts.get(graphic).start, index.total];
    let node = element, within = 0;
    if (anchor[1] >= 0) {
        let offsets = index.elements.get(element);
        if (offsets === undefined) {
            offsets = [];
            const walker = sourceText(element);
            let count = 0, units = 0;
            for (let text; (text = walker.nextNode());) {
                if ((units += text.length) > maxText || ++index.offsetNodes > 65536) {
                    offsets = null;
                    break;
                }
                const length = index.starts.has(text) ? index.starts.get(text).end - index.starts.get(text).start
                    : countedLength(text.data);
                if (length) offsets.push({node: text, start: count, end: count + length});
                count += length;
            }
            index.elements.set(element, offsets);
        }
        if (!offsets?.length || anchor[1] > offsets.at(-1).end) return [];
        const wanted = Math.min(offsets.at(-1).end - 1, Math.max(0, anchor[1] - (anchor[2] ? 0 : 1)));
        let first = 0, last = offsets.length;
        while (first < last) {
            const mid = (first + last) >>> 1;
            if (offsets[mid].end <= wanted) first = mid + 1;
            else last = mid;
        }
        node = offsets[first].node;
        within = anchor[1] - offsets[first].start;
    }
    if (index.starts.has(node)) {
        const unit = index.starts.get(node);
        return [unit.start + within, index.total];
    }
    // Empty elements and whitespace lie at the next source unit in DOM order.
    let first = 0, last = index.units.length;
    while (first < last) {
        const mid = (first + last) >>> 1;
        const other = index.units[mid].node;
        if (other === node || (node.compareDocumentPosition(other) & Node.DOCUMENT_POSITION_FOLLOWING))
            last = mid;
        else first = mid + 1;
    }
    return [first < index.units.length ? index.units[first].start : index.total, index.total];
}

// Publisher pagebreaks are often empty or hidden. Resolve their source order
// without asking for layout geometry or changing the displayed passage.
function sourceMarkers(fragments) {
    if (!Array.isArray(fragments) || !fragments.length || fragments.length > 16) return [];
    return fragments.map(fragment => {
        if (typeof fragment !== 'string') return [];
        const element = fragment ? document.getElementById(fragment) : document.body;
        const path = elementPath(element);
        if (!path) return [];
        const extent = sourceExtent([path, -1, true, 0]);
        return extent.length ? [[path, -1, true], extent] : [];
    });
}

function sourceAnchors(anchors) {
    if (!Array.isArray(anchors) || !anchors.length || anchors.length > 16) return [];
    return anchors.map(anchor => {
        const extent = sourceExtent([...anchor, 0]);
        return extent.length ? [anchor, extent] : [];
    });
}

function sourceFractionPosition(fraction) {
    const index = sourceUnitIndex();
    if (!index || !Number.isFinite(fraction) || fraction < 0 || fraction > 1) return null;
    const count = Math.min(index.total - 1, Math.floor(fraction * index.total));
    let first = 0, last = index.units.length;
    while (first < last) {
        const mid = (first + last) >>> 1;
        if (index.units[mid].end <= count) first = mid + 1;
        else last = mid;
    }
    const unit = index.units[first];
    if (unit.graphic) return [unit.node, 0, true];
    if (fraction === 1) return [unit.node, unit.node.length, false];
    const checkpoint = sourceCheckpoint(unit.checkpoints, 'count', count - unit.start);
    let remaining = count - unit.start - checkpoint.count, offset = checkpoint.offset;
    for (const character of unit.node.data.slice(offset)) {
        if (!uncounted(character)) {
            if (!remaining) break;
            --remaining;
        }
        offset += character.length;
    }
    return [unit.node, offset, true];
}

function sourcePosition(node, offset, element = node.parentElement) {
    const path = elementPath(element);
    if (!path || node.nodeType !== Node.TEXT_NODE || offset < 0 || offset > node.data.length)
        return null;
    const walker = sourceText(element);
    let count = 0, units = 0;
    for (let text; (text = walker.nextNode());) {
        const found = text === node;
        const end = found ? offset : text.length;
        units += end;
        if (units > maxText)
            return null;
        let index = 0;
        for (const character of text.data) {
            if (index >= end)
                break;
            index += character.length;
            if (index > end)
                return [path, count, true, 1]; // UTF-16 offset splits a surrogate pair.
            if (!uncounted(character))
                ++count;
        }
        if (found) {
            const next = offset < text.length && !uncounted(String.fromCodePoint(text.data.codePointAt(offset)));
            const previous = offset > 0 && !uncounted(text.data[offset - 1]);
            return [path, count, next || !previous, next || previous ? 0 : 1];
        }
    }
    return null;
}

function resolveSource(path, offset, after) {
    let element = document.body;
    if (!element || path.length > maxPath)
        return null;
    for (const index of path) {
        if (!Number.isInteger(index) || index < 0 || index >= element.children.length)
            return null;
        element = element.children[index];
    }
    if (offset < 0)
        return [element, 0, 0];
    const walker = sourceText(element);
    const target = after ? offset : offset - 1;
    let count = 0, units = 0, last;
    for (let text; (text = walker.nextNode());) {
        last = text;
        units += text.length;
        if (units > maxText)
            return [element, 0, 1];
        if (target < 0)
            return [text, 0, 0];
        let index = 0;
        for (const character of text.data) {
            if (!uncounted(character) && count++ === target)
                return [text, after ? index : index + character.length, 0];
            index += character.length;
        }
    }
    return last ? [last, last.length, offset === count ? 0 : 1] : [element, 0, 1];
}

function positionRect(node, offset, after) {
    if (node.nodeType === Node.ELEMENT_NODE)
        return node.getClientRects()[0];
    // Use the adjacent counted glyph when possible. A collapsed DOM range
    // at a line break may otherwise report the opposite side of the gap.
    const forward = (after && offset < node.length) || !offset;
    let start = forward ? offset : offset - 1;
    const unit = node.data.charCodeAt(start);
    if (!forward && unit >= 0xdc00 && unit <= 0xdfff && start > 0)
        --start;
    const range = document.createRange();
    range.setStart(node, start);
    range.setEnd(node, Math.min(node.length,
        start + (node.data.codePointAt(start) > 0xffff ? 2 : 1)));
    return range.getClientRects()[0];
}

function rangeIntersectsViewport(range, width, height) {
    for (const rect of range.getClientRects()) {
        if (rect.width > 0 && rect.height > 0 && rect.right > 0 && rect.left < width
            && rect.bottom > 0 && rect.top < height)
            return true;
    }
    return false;
}

// WebKit includes each text node's client rects in the enclosing range,
// even when it also reports an element's border box. Extra element rects may
// keep a batch in the scan. They cannot cause us to skip visible text.
function* visibleSourceNodes(range, width, height, trailing, work, batchNodes) {
    const walker = sourceText(document.body);
    const batch = [];
    const tryBounds = batchNodes && trailing && getComputedStyle(document.documentElement).direction !== 'rtl';
    const batchVisible = () => {
        if (batch.length === 1)
            return true;
        const first = trailing ? batch[batch.length - 1] : batch[0];
        const last = trailing ? batch[0] : batch[batch.length - 1];
        range.setStart(first, 0);
        range.setEnd(last, last.length);
        if (tryBounds) {
            if (work) ++work[2];
            const rect = range.getBoundingClientRect();
            // Only the minimum edges can safely reject a batch. WebKit's
            // float union can round its far edges inward on very wide ranges.
            if (rect.left >= width || rect.top >= height)
                return false;
            if (rect.width > 0 && rect.height > 0 && rect.right > 0 && rect.bottom > 0)
                return true;
        }
        if (work) ++work[2];
        return rangeIntersectsViewport(range, width, height);
    };
    const batchTextLimit = 4096;
    let visited = 0, units = 0, batchUnits = 0;
    for (let node = trailing ? walker.lastChild() : walker.nextNode(); node;
         node = trailing ? walker.previousNode() : walker.nextNode()) {
        units += node.length;
        if (++visited > 65536 || units > maxText)
            break;
        if (work) ++work[0];
        if (!node.length)
            continue;
        if (!batchNodes) {
            yield node;
            continue;
        }
        if (batch.length && (batch.length === 32 || batchUnits + node.length > batchTextLimit)) {
            if (batchVisible())
                yield* batch;
            batch.length = 0;
            batchUnits = 0;
        }
        if (node.length > batchTextLimit) {
            yield node;
            continue;
        }
        batch.push(node);
        batchUnits += node.length;
    }
    if (batch.length && batchVisible())
        yield* batch;
}

function visibleSource(width, height, trailing = false, work = null, batchNodes = false) {
    // Find the first visible text range in source order. Hit testing alone
    // can return a caret from an adjacent column in a fragmented paragraph.
    const range = document.createRange();
    const visible = () => {
        if (work) ++work[1];
        return rangeIntersectsViewport(range, width, height);
    };
    for (const node of visibleSourceNodes(range, width, height, trailing, work, batchNodes)) {
        range.selectNodeContents(node);
        if (!visible())
            continue;
        // The prefix begins intersecting the viewport at the first visible
        // character. Search in UTF-16 and round back from any split pair.
        let offset;
        if (trailing) {
            let lo = 0, hi = node.length - 1;
            while (lo < hi) {
                const mid = Math.ceil((lo + hi) / 2);
                range.setStart(node, mid);
                if (visible())
                    lo = mid;
                else
                    hi = mid - 1;
            }
            const low = node.data.charCodeAt(lo);
            if (lo > 0 && low >= 0xdc00 && low <= 0xdfff)
                --lo;
            offset = lo + (node.data.codePointAt(lo) > 0xffff ? 2 : 1);
        } else {
            let lo = 1, hi = node.length;
            while (lo < hi) {
                const mid = Math.floor((lo + hi) / 2);
                range.setEnd(node, mid);
                if (visible())
                    hi = mid;
                else
                    lo = mid + 1;
            }
            offset = lo - 1;
            const unit = node.data.charCodeAt(offset);
            if (offset > 0 && unit >= 0xdc00 && unit <= 0xdfff)
                --offset;
        }
        const position = sourcePosition(node, offset);
        if (position)
            return position;
    }
    if (trailing)
        return null;
    const elements = document.createTreeWalker(document.body, NodeFilter.SHOW_ELEMENT);
    for (let node, checked = 0; checked < 65536 && (node = elements.nextNode()); ++checked) {
        if (!['IMG', 'SVG', 'VIDEO', 'CANVAS', 'HR'].includes(node.tagName.toUpperCase()))
            continue;
        const rect = node.getClientRects()[0];
        if (rect && rect.width > 0 && rect.height > 0 && rect.right > 0 && rect.left < width
            && rect.bottom > 0 && rect.top < height) {
            const path = elementPath(node);
            if (path)
                return [path, -1, true, 0];
        }
    }
    return [[], -1, true, 1];
}

function visibleLinks(width, height, work = null, deferResolution = false) {
    const links = [];
    const anchors = document.getElementsByTagName('a');
    const source = new URL(document.URL);
    source.hash = '';
    const epub = 'http://www.idpf.org/2007/ops';
    const tokens = (element, name) => (element.getAttribute(name) || '').split(/\s+/);
    const epubTypes = element => (element.getAttributeNS(epub, 'type') || '').split(/\s+/);
    const sameBookUrl = value => {
        try {
            const uri = new URL(value, document.URL);
            if (uri.protocol === 'kobalt-epub:' && uri.host === source.host && !uri.search
                && !uri.username && !uri.password && uri.href.length <= 1800)
                return uri;
        } catch {
            // An invalid URL cannot identify a link.
        }
        return null;
    };
    const isNote = (element, uri) => {
        // A cross-chapter reference must identify itself. A same-chapter
        // reference can also identify the note through its destination.
        let note = uri.hash && (epubTypes(element).includes('noteref')
            || tokens(element, 'role').includes('doc-noteref')
            || tokens(element, 'rel').includes('footnote'));
        if (!note && uri.hash && uri.href.slice(0, -uri.hash.length) === source.href) {
            try {
                const target = document.getElementById(decodeURIComponent(uri.hash.slice(1)));
                note = target && (epubTypes(target).some(type => ['footnote', 'endnote'].includes(type))
                    || tokens(target, 'role').some(role => ['doc-footnote', 'doc-endnote'].includes(role)));
            } catch {
                // An invalid escape cannot identify an element.
            }
        }
        return Boolean(note);
    };
    for (let i = 0; i < Math.min(anchors.length, 65536) && links.length < 24; ++i) {
        if (work) ++work[0];
        const element = anchors[i];
        const value = element.getAttribute('href');
        if (!value || value.length > 1600)
            continue;
        let uri = deferResolution ? undefined : sameBookUrl(value);
        if (!deferResolution && !uri)
            continue;
        let note = uri ? isNote(element, uri) : undefined;
        if (work) ++work[1];
        for (const rect of element.getClientRects()) {
            const x = Math.max(0, Math.floor(rect.left));
            const y = Math.max(0, Math.floor(rect.top));
            const right = Math.min(width, Math.ceil(rect.right));
            const bottom = Math.min(height, Math.ceil(rect.bottom));
            if (right > x && bottom > y) {
                uri ??= sameBookUrl(value);
                if (!uri)
                    break;
                note ??= isNote(element, uri);
                links.push([uri.href, x, y, right - x, bottom - y, note]);
            }
            if (links.length === 24)
                break;
        }
    }
    return links;
}

function visibleImages(width, height) {
    const index = sourceUnitIndex();
    const images = [];
    if (!index) return images;
    for (const unit of index.graphics) {
        const element = unit.node;
        const image = element.localName === 'img' ? element
            : element.localName === 'svg' ? element.querySelector('image') : null;
        if (!image) continue;
        const address = image.localName === 'img' ? image.currentSrc || image.src
            : image.getAttribute('href') || image.getAttributeNS('http://www.w3.org/1999/xlink', 'href');
        if (!address) continue;
        let uri;
        try { uri = new URL(address, image.baseURI); } catch { continue; }
        if (uri.protocol !== 'kobalt-epub:' || uri.host !== new URL(document.URL).host
            || uri.search || uri.hash || uri.href.length > 1800) continue;
        for (const rect of element.getClientRects()) {
            const x = Math.max(0, Math.floor(rect.left)), y = Math.max(0, Math.floor(rect.top));
            const right = Math.min(width, Math.ceil(rect.right));
            const bottom = Math.min(height, Math.ceil(rect.bottom));
            if (right > x && bottom > y)
                images.push([uri.href, x, y, right - x, bottom - y, false]);
            if (images.length === 24) return images;
        }
    }
    return images;
}

function wordAtPoint(x, y) {
    const caret = document.caretRangeFromPoint(x, y);
    const node = caret && caret.startContainer;
    if (!node || node.nodeType !== Node.TEXT_NODE || !document.body.contains(node)
        || node.length > maxText || !Intl.Segmenter)
        return null;
    let text = node.data, caretOffset = caret.startOffset;
    let spans = [{node, begin: 0, end: node.length}];
    let root = node.parentElement;
    while (root?.parentElement && root.parentElement !== document.body
        && ['inline', 'contents'].includes(getComputedStyle(root).display))
        root = root.parentElement;
    if (root && root !== document.body) {
        const walker = sourceText(root), joined = [];
        let units = 0, visited = 0, found = false;
        for (let part; (part = walker.nextNode());) {
            if (++visited > 512 || joined.length === 256 || units + part.length > 8192) { found = false; break; }
            if (part.parentElement.closest('script,style,[hidden]')) continue;
            const style = getComputedStyle(part.parentElement);
            if (style.display === 'none' || style.visibility === 'hidden' || style.visibility === 'collapse') continue;
            if (part === node) { caretOffset = units + caret.startOffset; found = true; }
            joined.push({node: part, begin: units, end: units + part.length});
            units += part.length;
        }
        if (found) {
            spans = joined;
            text = joined.map(part => part.node.data).join('');
        } else caretOffset = caret.startOffset;
    }
    const segments = new Intl.Segmenter(undefined, {granularity: 'word'}).segment(text);
    // WebKit can place the caret on either edge of the glyph under the pointer.
    // Map the chosen word back through inline markup without changing the DOM.
    for (const offset of [caretOffset, caretOffset - 1]) {
        let word = segments.containing(offset);
        if (!word || !word.isWordLike || word.segment.length > 256)
            continue;
        const character = String.fromCodePoint(text.codePointAt(offset));
        if (/\p{Script=Han}/u.test(character))
            word = {segment: character, index: offset};
        const first = spans.find(part => part.begin <= word.index && word.index < part.end);
        const finish = word.index + word.segment.length;
        const last = spans.find(part => part.begin < finish && finish <= part.end);
        if (!first || !last) continue;
        const range = document.createRange();
        range.setStart(first.node, word.index - first.begin);
        range.setEnd(last.node, finish - last.begin);
        const rects = Array.from(range.getClientRects());
        if (!rects.some(r => r.left <= x && x < r.right && r.top <= y && y < r.bottom))
            continue;
        const start = sourcePosition(first.node, range.startOffset);
        const end = sourcePosition(last.node, range.endOffset);
        if (!start || !end)
            return null;
        const bounds = range.getBoundingClientRect();
        const left = Math.max(0, Math.floor(bounds.left));
        const top = Math.max(0, Math.floor(bounds.top));
        const right = Math.min(innerWidth, Math.ceil(bounds.right));
        const bottom = Math.min(innerHeight, Math.ceil(bounds.bottom));
        return [word.segment, start, end, left, top, right - left, bottom - top];
    }
    return null;
}

function rangeRects(first, last) {
    const resolve = value => resolveSource(
        value[0] ? value[0].split(',').map(Number) : [], value[1], Boolean(value[2]));
    const start = first[1] === -1 && !first[0] ? [document.body, 0, 0] : resolve(first);
    const end = last[1] === -1 && !last[0]
        ? [document.body, document.body.childNodes.length, 0] : resolve(last);
    if (!start || start[2] || !end || end[2])
        return null;
    const range = document.createRange();
    range.setStart(start[0], start[1]);
    range.setEnd(end[0], end[1]);
    if (range.collapsed)
        return null;
    const visible = [];
    for (const rect of range.getClientRects()) {
        const x = Math.max(0, Math.floor(rect.left));
        const y = Math.max(0, Math.floor(rect.top));
        const right = Math.min(innerWidth, Math.ceil(rect.right));
        const bottom = Math.min(innerHeight, Math.ceil(rect.bottom));
        if (right > x && bottom > y)
            visible.push([x, y, right - x, bottom - y]);
        if (visible.length === 64)
            break;
    }
    const endpoint = (position, leading) => {
        const [node, offset] = position;
        if (node.nodeType !== Node.TEXT_NODE)
            return [];
        const rect = positionRect(node, offset, leading);
        if (!rect)
            return [];
        const style = getComputedStyle(node.parentElement);
        const vertical = style.writingMode.startsWith('vertical');
        const backwards = leading !== (style.direction === 'rtl');
        const fixed = Math.round(vertical
            ? (backwards ? rect.top : rect.bottom) : (backwards ? rect.left : rect.right));
        const first = Math.round(vertical ? rect.left : rect.top);
        const last = Math.round(vertical ? rect.right : rect.bottom);
        if (fixed < 0 || fixed > (vertical ? innerHeight : innerWidth) || first < 0
            || last > (vertical ? innerWidth : innerHeight) || first >= last)
            return [];
        return [fixed, first, last, (vertical ? 3 : 1) + Number(!backwards)];
    };
    return [visible, endpoint(start, true), endpoint(end, false),
        getComputedStyle(document.body).writingMode.startsWith('vertical')];
}
