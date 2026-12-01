import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {join} from 'node:path';
const root = process.argv[2];
const diagnostic = process.argv[3] === '--diagnostic';
assert(root, 'Pass a completed paint-guard cohort');
const read = file => readFileSync(join(root, file), 'utf8').trim().split('\n').map(JSON.parse);
for (const alpha of ['opaque', 'transparent'])
    for (const fixture of ['opaque', 'dark', 'transparent', 'translucent', 'opacity', 'transform',
                           'clip', 'legacyClip', 'reflection', 'mask', 'filter', 'radius', 'hidden',
                           'blend', 'contain', 'image', 'textClip', 'short']) {
        for (const treatment of ['baseline', 'candidate']) {
            const trace =
                readFileSync(join(root, `${treatment}-${alpha}-${fixture}.trace`), 'utf8');
            assert(!/CRITICAL|AddressSanitizer|runtime error:/.test(trace),
                   fixture + ': runtime diagnostic');
            const skips =
                trace.split('\n').filter(line => line.startsWith('pag4-paint-skip pag4-'));
            if (!diagnostic || treatment === 'baseline')
                assert.equal(skips.length, 0, fixture + ': instrumented production SDK');
            else if (alpha === 'opaque' && [ 'opaque', 'dark', 'short' ].includes(fixture))
                assert(skips.length > 0, fixture + ': optimization never used');
            else
                assert.equal(skips.length, 0, fixture + ': unsafe optimization path');
        }
        const a = read(`baseline-${alpha}-${fixture}.jsonl`);
        const b = read(`candidate-${alpha}-${fixture}.jsonl`);
        assert.equal(a.length, 10, fixture + ': incomplete baseline');
        assert.equal(b.length, a.length, fixture + ': incomplete candidate');
        for (let i = 0; i < a.length; ++i) {
            assert.equal(a[i].step, i);
            assert.equal(b[i].step, i);
            assert.equal(a[i].data.fixture, fixture);
            assert.equal(a[i].snapshot, b[i].snapshot, `${alpha} ${fixture} ${i}: pixels`);
            assert.deepEqual(a[i].data, b[i].data, `${alpha} ${fixture} ${i}: geometry/style`);
            assert.equal(a[i].nativeCount, b[i].nativeCount,
                         `${alpha} ${fixture} ${i}: native count`);
        }
    }
console.log(
    'Opaque/translucent/transparent and effected roots preserve baseline pixels through reflow, gaps and final-spread paints.');
