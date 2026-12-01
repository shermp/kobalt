import assert from 'node:assert/strict';
import {readdirSync, readFileSync} from 'node:fs';
import {join} from 'node:path';

const root = process.argv[2];
assert(root, 'Pass build/pag3');
const read = path => readFileSync(path, 'utf8').trim().split('\n').map(JSON.parse);
for (const file of readdirSync(join(root, 'pag34/fixed')).filter(f => f.endsWith('.jsonl'))) {
    const a = read(join(root, 'pag34/fixed', file)), b = read(join(root, 'pag34/pag35-skip', file));
    assert.equal(a.length, 10);
    assert.equal(b.length, 10);
    for (let i = 0; i < a.length; i++) {
        assert.equal(a[i].snapshot, b[i].snapshot, file + ': pixels');
        assert.deepEqual(
            a[i].data.normalFragments, b[i].data.normalFragments, file + ': text geometry');
        assert.deepEqual(a[i].data.samples, b[i].data.samples, file + ': source/scroll geometry');
    }
}
for (const fixture of ['fixed'])
    for (const direction of ['ltr', 'rtl', 'vertical-rl', 'vertical-lr'])
        for (const variant of ['body', 'pages', 'columns']) {
            const file = `${fixture}-${direction}-${variant}.jsonl`;
            const a = read(join(root, 'pag35/final-paint-control', file)),
                  b = read(join(root, 'pag35/final-paint-skip', file));
            assert.equal(a.length, 10);
            assert.equal(b.length, 10);
            for (let i = 0; i < a.length; i++) {
                assert.equal(
                    a[i].snapshot, b[i].snapshot, file + ': incomplete final-spread paint');
                assert.deepEqual(a[i].data, b[i].data, file + ': spread geometry');
            }
        }
const margins = read(join(root, 'pag32/viewport-c-themed/data.jsonl'));
for (const name of ['viewport-c-pag35-skip', 'viewport-c-pag35-zero-gap']) {
    const rows = read(join(root, 'pag32', name, 'data.jsonl'));
    assert.equal(rows.length, margins.length);
    for (let i = 0; i < rows.length; i++) {
        assert.equal(rows[i].snapshot, margins[i].snapshot, name + ': margin/dark paint');
        assert.deepEqual(rows[i].data, margins[i].data, name + ': margin geometry');
    }
}
for (const variant of ['body', 'pages', 'columns'])
    for (const tag of ['pag35-skip', 'pag35-skip-asan']) {
        const text = readFileSync(join(root, 'pag32', `${tag}-${variant}.log`), 'utf8');
        assert(!/AddressSanitizer|runtime error:|CRITICAL|Aborted/.test(text),
            tag + ': host diagnostics');
        assert(/host margins:/.test(text), tag + ': incomplete real-client run');
    }
const gapRows = read(join(root, 'pag35/gap-scope-check/fixed-ltr-pages.jsonl'));
const finalRows = read(join(root, 'pag35/final-paint-skip/fixed-ltr-pages.jsonl'));
assert.equal(gapRows.length, 8);
for (const row of gapRows)
    assert.equal(row.snapshot, finalRows[row.step].snapshot, 'Actual-gap final paint');
const gapEvents = readFileSync(join(root, 'pag35/gap-scope-check/webkit.tsv'), 'utf8')
    .trim().split('\n').slice(1).map(line => line.split('\t'))
    .filter(row => row[1] === 'PaginationBackground');
assert(gapEvents.some(row => row[8] === '0'));
assert(gapEvents.some(row => row[8] === '1'));
console.log(
    'Publisher pixels, source geometry, incomplete final spreads, light/dark margins and real-client checks preserve the baseline output.');
