import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {join} from 'node:path';
const root = process.argv[2];
assert(root, 'Pass build/pag3/pag33');
const read = (cohort, name, start = 0) => {
    const path = join(root, cohort, name);
    const rows = readFileSync(path + '.jsonl', 'utf8').trim().split('\n').map(JSON.parse);
    assert.equal(rows.length, 10 - start, path + ': incomplete transitions');
    assert.equal(readFileSync(path + '.trace', 'utf8'), '', path + ': unexpected diagnostics');
    return rows;
};
const summary = [];
const check = (rows, name, fixedReliable = false) => {
    let spreadsWithoutLinks = 0, spreadsWithoutSource = 0, countDisagreements = 0;
    for (const [step, r] of rows.entries()) {
        assert.equal(r.step, step);
        const d = r.data, [width, height] = d.viewport;
        assert.equal(d.length, Math.floor((width - (d.leaves - 1) * d.gap) / d.leaves));
        assert.equal(d.spreadStride, d.leaves * (d.length + d.gap));
        assert.equal(d.spreads, Math.ceil(d.logicalPages / d.leaves));
        assert.equal(d.samples.length, d.spreads * 2);
        assert.notEqual(d.restored, false, name + ': source did not survive reflow');
        const seen = new Set();
        for (const [i, s] of d.samples.entries()) {
            assert.equal(s.spread, i < d.spreads ? i : 2 * d.spreads - 1 - i);
            assert.equal(s.actual, s.requested, name + ': scroll did not align');
            if (!s.links.length) ++spreadsWithoutLinks;
            if (s.first[1] < 0) ++spreadsWithoutSource;
            assert.equal(s.links.length, s.hits.length);
            for (const [j, l] of s.links.entries()) {
                seen.add(l[0]);
                assert(l[1] >= 0 && l[2] >= 0 && l[1] + l[3] <= width && l[2] + l[4] <= height);
                assert.equal(s.hits[j]?.[0], 'Anchorword', name + ': live hit');
                const selection = s.selections[j];
                assert(selection?.[0].length && selection[1].length && selection[2].length, name + ': live selection endpoints');
                for (const [x,y,w,h] of selection[0]) assert(x >= 0 && y >= 0 && x+w <= width && y+h <= height && w > 0 && h > 0);
            }
            if (s.links.length > 1) assert(s.across?.[0].length >= 2, name + ': cross-leaf annotation geometry');
            if (i < d.spreads) assert.deepEqual(s, d.samples[2*d.spreads - 1 - i], name + ': backward navigation changed content');
        }
        if (!d.control && r.nativeCount !== d.logicalPages) ++countDisagreements;
        if (fixedReliable) {
            const count = step === 9 ? 5 : 9;
            assert.equal(d.logicalPages, count, name + ': fixed leaf count');
            assert.equal(seen.size, count, name + ': omitted a leaf');
            for (const s of d.samples) assert.equal(s.links.length, Math.min(d.leaves, count - s.spread*d.leaves), name + ': incomplete spread');
        }
    }
    summary.push({name, spreadsWithoutLinks, spreadsWithoutSource, countDisagreements});
};
for (const fixture of ['fixed', 'flow']) for (const direction of ['ltr','rtl','vertical-rl','vertical-lr']) {
    for (const variant of ['body','pages','columns']) {
        const name = `${fixture}-${direction}-${variant}`;
        check(read('matrix', name), name, fixture === 'fixed' && (variant === 'body' ? ['ltr','rtl'].includes(direction) : direction === 'vertical-rl'));
    }
}
const body = read('reattach-ltr', 'fixed-ltr-body');
for (const variant of ['body','pages','columns']) {
    const name = 'fixed-ltr-' + variant, rows = read('reattach-ltr', name);
    check(rows, 'reattach/' + name, true);
    for (const [i,r] of rows.entries()) {
        assert.equal(r.snapshot, body[i].snapshot, name + ': diagnostic reattachment pixel mismatch');
        assert.deepEqual(r.data.samples, body[i].data.samples, name + ': diagnostic geometry mismatch');
    }
}
for (const fixture of ['fixed','flow']) for (const direction of ['vertical-rl','vertical-lr']) for (const variant of ['body','pages','columns']) {
    const name = `${fixture}-${direction}-${variant}`;
    check(read('vertical-axis-final', name), 'axis/' + name, fixture === 'fixed' && direction === 'vertical-rl');
}
const initial = read('initial-spread', 'fixed-ltr-body', 2);
for (const variant of ['body','pages','columns']) {
    const rows = read('initial-spread', 'fixed-ltr-' + variant, 2);
    assert.equal(rows[0].step, 2);
    assert.equal(rows[0].data.logicalPages, 9);
    assert.equal(rows[0].snapshot, initial[0].snapshot, 'Fresh native spread pixel mismatch');
    assert.deepEqual(rows[0].data.samples, initial[0].data.samples);
    const chapter = rows.at(-1).data;
    assert.equal(chapter.logicalPages, 5);
    assert.equal(chapter.samples[0].spread, 0);
    assert.equal(chapter.samples[0].actual, 0);
    assert.match(chapter.samples[0].links[0][0], /next\.xhtml#leaf0$/);
}
assert(summary.some(s => s.name === 'fixed-ltr-pages' && s.spreadsWithoutLinks > 0), 'Update native transition limitation');
assert.equal(readFileSync(join(root, 'asan.trace'), 'utf8'), '', 'ASan/UBSan/GLib diagnostics');
const asan = readFileSync(join(root, 'asan.jsonl'), 'utf8').trim().split('\n').map(JSON.parse);
check(asan, 'asan', true);
console.log('Spread alignment, forward/backward identity, source restoration, live hits, selection endpoints and cross-leaf geometry verified.');
console.log('Native transition failures and unadapted vertical body controls remain explicit limitations.');
console.log(JSON.stringify(summary, null, 2));
