import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {readFileSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {inflateSync} from 'node:zlib';

const root = process.argv[2];
assert(root, 'Pass PAG3.6 results root');
const groups = new Map(), images = new Map();
function add(layout, variant, metric, value) {
    assert(Number.isFinite(value) && value >= 0, metric);
    const key = [ layout, variant, metric ].join('|');
    if (!groups.has(key))
        groups.set(key, []);
    groups.get(key).push(value);
}
function paperHash(file) {
    const bytes = readFileSync(file);
    assert.equal(bytes.subarray(0, 8).toString('hex'), '89504e470d0a1a0a');
    let width = 0, height = 0, parts = [];
    for (let i = 8; i < bytes.length;) {
        const n = bytes.readUInt32BE(i), type = bytes.subarray(i + 4, i + 8).toString(),
              data = bytes.subarray(i + 8, i + 8 + n);
        if (type === 'IHDR') {
            width = data.readUInt32BE(0);
            height = data.readUInt32BE(4);
            assert.equal(data[8], 8);
            assert.equal(data[9], 2);
        }
        if (type === 'IDAT')
            parts.push(data);
        i += n + 12;
    }
    assert.equal(width, 1440);
    assert.equal(height, 1920);
    const pixels = inflateSync(Buffer.concat(parts)), stride = 1 + width * 3;
    assert.equal(pixels.length, stride * height);
    const hash = createHash('sha256');
    for (let y = 60; y < 1856; y++) {
        assert.equal(pixels[y * stride], 0, 'Expected adapter PNG without filters');
        hash.update(pixels.subarray(y * stride + 1, (y + 1) * stride));
    }
    return hash.digest('hex');
}
const sessions = [];
for (const layout of ['single', 'spread'])
    for (const variant of ['control', 'pages', 'columns', 'optimized'])
        for (const trial of [1, 2, 3]) {
            const label = `${trial}-${variant}-${layout}`, dir = join(root, 'live-' + label);
            const data = JSON.parse(readFileSync(join(dir, 'samples.json')));
            assert.equal(data.scenario, 'webkit.pagination.turns');
            assert.equal(data.samples.length, 20, label);
            assert(data.opening && data.opening.pid === 236, label + ': unexpected Nickel process');
            add(layout, variant, 'opening-ms', data.opening.total_ms);
            const events =
                readFileSync(join(dir, 'events.jsonl'), 'utf8').trim().split('\n').map(JSON.parse);
            const frames = events.filter(e => e.event === 'wpe-frame');
            assert(frames.length >= 20, label + ': missing published pages');
            assert(frames.every(e => e.spine === 0 && e.font_pixels === 46),
                   label + ': publication or appearance changed');
            assert(events.some(e => e.event === 'reader-hidden'),
                   label + ': missing close completion');
            const base = data.samples[0].input.page;
            for (const [i, s] of data.samples.entries()) {
                const direction = i % 2 ? -1 : 1;
                assert.equal(s.direction, direction);
                assert.equal(s.input.direction, direction);
                assert.equal(s.input.accepted, true);
                assert.equal(s.input.busy, false);
                assert.equal(s.input.page, base + (i % 2));
                assert.equal(s.painted.page, base + (i % 2 ? 0 : 1), label + ': position drift');
                assert.equal(s.input.pid, 236);
                assert.equal(s.painted.pid, 236);
                assert.equal(s.flush.pid, 236);
                assert.equal(s.flush.operation, 'display-flush');
                assert.equal(s.input_to_flush_ms, s.flush.monotonic_ms - s.input.monotonic_ms);
                add(layout, variant, 'paint-ms', s.painted.elapsed_ms);
                add(layout, variant, 'flush-ms', s.input_to_flush_ms);
                add(layout, variant, direction === 1 ? 'forward-ms' : 'backward-ms',
                    s.painted.elapsed_ms);
            }
            const hash = paperHash(join(dir, 'page.png')), key = layout + '|' + variant;
            if (images.has(key))
                assert.equal(hash, images.get(key),
                             label + ': reading pixels changed across trials');
            else
                images.set(key, hash);
            sessions.push({label, base, paper_sha256 : hash, opening_ms : data.opening.total_ms});
        }
for (const layout of ['single', 'spread'])
    assert.equal(images.get(layout + '|pages'), images.get(layout + '|optimized'),
                 layout + ': optimized reading pixels changed');
const rows = [];
for (const [key, values] of groups) {
    const [layout, variant, metric] = key.split('|'), sorted = [...values ].sort((a, b) => a - b),
                            n = sorted.length;
    rows.push({
        layout,
        variant,
        metric,
        n,
        median : (sorted[(n - 1) >> 1] + sorted[n >> 1]) / 2,
        p95 : sorted[Math.ceil(n * .95) - 1],
        min : sorted[0],
        max : sorted[n - 1]
    });
}
for (const r of rows)
    r.relative = r.median / rows.find(c => c.layout === r.layout && c.variant === 'control' &&
                                           c.metric === r.metric)
                                .median;
writeFileSync(join(root, 'live-summary.json'), JSON.stringify({rows, sessions}, null, 2) + '\n');
writeFileSync(join(root, 'live-summary.tsv'),
              'layout\tvariant\tmetric\tn\tmedian\tp95\trelative\n' +
                  rows.map(r => [r.layout, r.variant, r.metric, r.n, r.median.toFixed(3),
                                 r.p95.toFixed(3), r.relative.toFixed(3)]
                                    .join('\t'))
                      .join('\n') +
                  '\n');
console.log(
    'Live trials: paired inputs, publication/font/PID, close completion, deterministic paper and optimized pixel parity verified');
