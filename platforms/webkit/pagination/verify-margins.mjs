import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {join} from 'node:path';
const root = process.argv[2];
assert(root, 'Pass build/pag3/pag32');
const matrix = {};
const failures = {};
for (const label of ['viewport', 'css', 'clone', 'viewport-themed']) {
    const strategy = label === 'viewport-themed' ? 'viewport' : label;
    for (const variant of ['a', 'c']) {
        const name = label === 'viewport-themed' ? 'viewport-' + variant + '-themed' : strategy + '-' + variant;
        const path = join(root, name);
        const rows = readFileSync(join(path, 'data.jsonl'), 'utf8').trim().split('\n').map(JSON.parse);
        assert.equal(rows.length, 7 * 8 * 3, name + ': incomplete matrix');
        assert.equal(readFileSync(join(path, 'trace.log'), 'utf8'), '', name + ': unexpected diagnostics');
        matrix[name] = rows;
        failures[name] = 0;
        for (const [index, row] of rows.entries()) {
            assert.equal(row.step, Math.floor(index / 24));
            assert.equal(row.case, Math.floor(index / 3) % 8);
            assert.equal(row.capture, index % 3);
            if (variant === 'c' && [1, 3].includes(row.step)) continue;
            const d = row.data;
            const [x, y, width, height] = d.content;
            assert.equal(d.strategy, strategy);
            assert.equal(d.actual, d.requested, name + ': page did not align');
            assert.notEqual(d.restored, false, name + ': source restoration failed');
            assert.equal(d.bodyMargin, '0px', name + ': publisher margin normalization changed');
            assert(Math.abs(d.unit[0] - d.viewport[0] / 10) < .1, name + ': vw units');
            assert(Math.abs(d.unit[1] - d.viewport[1] / 10) < .1, name + ': vh units');
            assert.equal(d.background, row.case === 6 ? 'rgb(0, 0, 0)' : 'rgb(255, 255, 255)');
            const escaped = d.textRects.some(r => r[0] < x - .1 || r[1] < y - .1
                || r[2] > x + width + .1 || r[3] > y + height + .1);
            if (escaped) ++failures[name];
            if (strategy === 'viewport' || variant === 'a') assert(!escaped, name + ': text escaped content');
            if (d.hit) {
                assert.equal(d.hit[0], 'Anchorword');
                assert(d.selection && d.selection[0].length > 0, name + ': missing live selection');
            }
            if (strategy === 'viewport') {
                assert.deepEqual(d.viewport, [d.body[0] - d.margins[1] - d.margins[3],
                    d.body[1] - d.margins[0] - d.margins[2]]);
                assert.equal(d.bodyPadding, '0px');
            } else assert.deepEqual(d.viewport, d.body);
        }
    }
}
const geometry = r => [r.data.viewport, r.data.extent, r.data.textRects, r.snapshot];
const differences = [];
for (const suffix of ['', '-themed']) {
    for (let i = 0; i < matrix['viewport-a' + suffix].length; ++i) {
        const a = matrix['viewport-a' + suffix][i], c = matrix['viewport-c' + suffix][i];
        if ([1, 3].includes(c.step)) continue;
        const compact = c.step === 5 && c.case === 2;
        if (compact) {
            assert.deepEqual(geometry(a).slice(0, 2), geometry(c).slice(0, 2));
            differences.push({kind: 'compact-fragmentation', step: c.step, case: c.case, capture: c.capture, suffix});
        } else {
            assert.deepEqual(geometry(a).slice(0, 3), geometry(c).slice(0, 3), 'Viewport fragment geometry mismatch');
            if (c.case === 6 && !suffix) {
                assert.notEqual(a.snapshot, c.snapshot, 'Update the native base-background finding');
                differences.push({kind: 'base-background', step: c.step, capture: c.capture});
            } else assert.equal(a.snapshot, c.snapshot, 'Viewport snapshot mismatch after matching base background');
        }
    }
}
for (const variant of ['a', 'c'])
    for (let i = 0; i < matrix['css-' + variant].length; ++i)
        assert.deepEqual(geometry(matrix['css-' + variant][i]), geometry(matrix['clone-' + variant][i]),
            'Update the documented box-decoration-break result');
assert(failures['css-c'] > 0 && failures['clone-c'] > 0, 'Update the native CSS fragment-margin limitation');
const pageRows = readFileSync(join(root, 'page-c/data.jsonl'), 'utf8').trim().split('\n').map(JSON.parse);
assert.equal(pageRows.length, 7 * 8 * 3, 'Incomplete native page-style comparison');
assert.equal(readFileSync(join(root, 'page-c/trace.log'), 'utf8'), '');
failures['page-c'] = 0;
for (const r of pageRows.filter(r => ![1,3].includes(r.step))) {
    const d = r.data, [x,y,w,h] = d.content;
    assert.equal(d.actual, d.requested);
    assert.notEqual(d.restored, false);
    if (d.textRects.some(a => a[0] < x-.1 || a[1] < y-.1 || a[2] > x+w+.1 || a[3] > y+h+.1))
        ++failures['page-c'];
}
assert(failures['page-c'] > 0, 'Update the native page-style dynamic margin limitation');
console.log('Viewport margin geometry, source reflow, dark mode, live selection and final-page alignment verified.');
console.log('Body-column CSS padding verified; native CSS padding escapes the requested margins, including clone.');
console.log(JSON.stringify({failures, differences}));
