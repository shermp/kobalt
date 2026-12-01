import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {join} from 'node:path';
const root = process.argv[2];
assert(root, 'Pass build/pag3/pag35');
const variants = [ 'control', 'pages', 'columns' ];
const readJson = path => JSON.parse(readFileSync(path, 'utf8'));
const median = a => {
    a = [...a ].sort((a, b) => a - b);
    return (a[(a.length - 1) >> 1] + a[a.length >> 1]) / 2;
};
const signature
    = path => readFileSync(path, 'utf8')
                  .split('\n')
                  .filter(l => l.startsWith('cold-frame ') || l.startsWith('cold-source '))
                  .map(l => l.replace(/pid=\d+ request=\d+ /, '')
                           .replace(/ roundtrip_ms=[\d.]+/, ''));
for (const arch of ['native', 'arm']) {
    for (const [label, fixtures, trials, modes] of [
             [ 'matrix', [ 'short-flow', 'long-flow' ], 3, [ 'off', 'coarse' ] ],
             [ 'paint', [ 'short-flow', 'long-flow' ], 3, [ 'fill', 'skip' ] ],
             [ 'detail', [ 'long-flow', 'images-flow' ], 1, [ 'detail' ] ],
             [ 'preview-flow', [ 'synthetic-flow' ], 1, [ 'fill', 'skip' ] ]]) {
        for (const fixture of fixtures)
            for (const variant of variants)
                for (let trial = 1; trial <= trials; trial++)
                    for (const mode of modes)
                        assert.equal(
                            readFileSync(join(root, `${label}-${arch}`,
                                             `${fixture}-${variant}-${trial}-${mode}`, 'status'),
                                'utf8')
                                .trim(),
                            '0', 'Missing or failed planned case');
    }
    const baseline = readJson(join(root, 'matrix-' + arch, 'operations.json'));
    for (const row of baseline.filter(r => r.mode === 'coarse' && r.kind === 'turn'))
        for (const kind of ['FullLayout', 'SubtreeLayout', 'StyleResolve', 'MediaQueries',
                 'PageStyle', 'PaginationSet'])
            assert.equal(row[kind + '_count'], 0, arch + ': unexpected retained-turn ' + kind);
    const detail = readJson(join(root, 'detail-' + arch, 'operations.json'));
    const calls
        = variant => detail
                         .filter(r => r.fixture === 'long-flow' && r.variant === variant
                                 && r.kind === 'cross-first')
                         .map(r => [r.TextWidth_calls, r.HarfBuzz_calls, r.InlineLayout_calls,
                                  r.LinePagination_calls, r.WidowRestart_calls]);
    for (const variant of variants)
        assert.deepEqual(calls(variant), calls('control'), arch + ': extra text or shaping calls');
    const paint = readJson(join(root, 'paint-' + arch, 'operations.json'));
    for (const fixture of ['short-flow', 'long-flow']) {
        const a = signature(join(root, 'matrix-' + arch, `${fixture}-control-1-off`, 'log'));
        const b = signature(join(root, 'paint-' + arch, `${fixture}-control-1-fill`, 'log'));
        assert.deepEqual(a, b, arch + ': baseline-to-experiment fingerprint/source drift');
    }
    for (const variant of ['pages', 'columns']) {
        const values = mode => paint
                                   .filter(r => r.fixture === 'long-flow' && r.variant === variant
                                           && r.mode === mode && r.kind === 'turn')
                                   .map(r => r.PaginationBackground_cpu_ms);
        assert(median(values('skip')) < median(values('fill')) / 10,
            arch + ': background-fill knob was not effective');
    }
    const previews = readJson(join(root, 'preview-flow-' + arch, 'operations.json'));
    for (const row of previews.filter(r => r.kind === 'preview'))
        assert.equal(row.FullLayout_count, 0, arch + ': preview introduced layout');
}
console.log(
    'Planned cohorts complete; retained-turn phase invariants, equal text work, cross-build fingerprints/sources and isolated background-fill attribution verified.');
