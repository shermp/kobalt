// No dependencies: verify the saved PAG3.1 stock and experimental matrix.
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {join} from 'node:path';
const root = process.argv[2];
assert(root, 'Pass build/pag3/pag31');
const modes = [true, false, true, false, true, true, true];
const rows = (label, variant) => {
    const path = join(root, label, variant + '.jsonl');
    const records = readFileSync(path, 'utf8').trim().split('\n').map(JSON.parse);
    assert.equal(records.length, 7 * 8 * 3, path + ': incomplete matrix');
    records.forEach((record, i) => {
        assert.equal(record.step, Math.floor(i / 24));
        assert.equal(record.case, Math.floor(i / 3) % 8);
        assert.equal(record.capture, i % 3);
        const expected = {paged: variant === 'c' && modes[record.step],
            scroll: !(variant === 'c' && modes[record.step]), screen: true, print: false,
            narrow: record.step !== 5};
        if (record.case === 0 && record.capture === 0 && record.step > 0) {
            const changes = [];
            if (variant === 'c' && modes[record.step] !== modes[record.step - 1])
                changes.push(['paged', expected.paged], ['scroll', expected.scroll]);
            if (record.step === 5 || record.step === 6) changes.push(['narrow', expected.narrow]);
            assert.deepEqual(record.data.events.toSorted(), changes.toSorted(), path + ': change events');
        }
        for (const observation of [record.data.preMutation, record.data]) {
            assert.deepEqual(observation.fresh, expected, path + ': fresh query');
            assert.deepEqual(observation.retained, expected, path + ': retained query');
            for (const [key, value] of Object.entries(expected))
                assert.equal(observation.styles[key], value ? 'yes' : 'no', path + ': media style');
        }
    });
    assert.equal(readFileSync(join(root, label, variant + '.trace'), 'utf8'), '', path + ': diagnostics');
    return records;
};
const geometry = r => ({snapshot: r.snapshot, extent: r.data.extent, samples: r.data.samples});
for (const variant of ['a', 'c']) {
    const stock = rows('stock-pages', variant);
    const disabled = rows('margins-disabled', variant);
    const enabled = rows('margins-enabled', variant);
    for (let i = 0; i < stock.length; ++i) {
        const r = stock[i];
        const baseline = stock[r.step * 24 + r.capture];
        assert.deepEqual(geometry(r), geometry(baseline), 'Stock page-rule effect');
        assert.deepEqual(geometry(disabled[i]), geometry(r), 'Disabled patch changes output');
        if (variant === 'a' || !modes[r.step])
            assert.deepEqual(geometry(enabled[i]), geometry(r), 'Patch changed unpaginated mode');
        const parsed = r.data.parsed;
        if (r.case === 1) {
            assert.equal(parsed[0].descriptors.size, '300px 400px');
            assert.equal(parsed[0].descriptors['margin-left'], '43px');
        }
        if (r.case === 2) assert.equal(parsed[0].selector, ':first');
        if (r.case === 3) assert.deepEqual(parsed.map(rule => rule.selector), [':left', ':right']);
        if (r.case === 4) assert.equal(parsed.length, 0, ':blank unexpectedly parsed');
        if (r.case === 7) assert(!parsed[0].text.includes('@top-center'), 'Margin box unexpectedly parsed');
        if (r.case === 5) assert.equal(parsed[1].descriptors.page, 'chapter');
        if (r.case === 6) assert.equal(parsed[0].descriptors['counter-increment'], 'page 1');
    }
    // The small root-style proof is intentionally not accepted for dynamic margins:
    // the first paginated layout remains unpadded after changing @page.
    if (variant === 'c') {
        const failedReflow = enabled.find(r => r.step === 0 && r.case === 1 && r.capture === 0);
        assert.equal(failedReflow.data.samples[0].rects.first[0][0], 0, 'Update the documented dynamic-margin limitation');
    }
}
const staticRows = rows('margins-static', 'c');
for (const r of staticRows.filter(r => modes[r.step])) {
    const first = r.data.samples[0].rects.first[0];
    assert.equal(first[0], 43, 'Static experimental left margin');
    assert.equal(first[1], 17, 'Static experimental top margin');
    assert.equal(first[2], r.data.viewport[0] - 43 - 29, 'Static content width');
    for (const [index, fragment] of r.data.samples[0].rects.first.entries()) {
        assert(fragment[1] + fragment[3] <= r.data.viewport[1] - 31, 'Static bottom margin');
        assert.equal(fragment[0], 43 + index * r.data.viewport[0], 'Static page stride');
    }
}
console.log('PAG3.1: media transitions, stock page-rule matrix, static screen margins and dynamic-margin limitation verified.');
