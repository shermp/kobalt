import assert from 'node:assert/strict';
import {existsSync, readdirSync, readFileSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const root = process.argv[2];
const transitions = process.argv[3] === '--transitions';
assert(root, 'Pass a completed cohort');
const variantOption = process.argv.slice(3).find(arg => arg.startsWith('--variants='));
const variants = variantOption ? variantOption.slice('--variants='.length).split(',')
                               : [ 'control', 'pages', 'columns', 'optimized' ];
assert(variants.length && new Set(variants).size === variants.length &&
           variants.every(v => ['control', 'pages', 'columns', 'optimized'].includes(v)),
       'Pass distinct known variants');
const fields = line =>
    Object.fromEntries(line.trim().split(/\s+/).slice(1).filter(x => x.includes('=')).map(x => {
        const i = x.indexOf('=');
        return [ x.slice(0, i), x.slice(i + 1) ];
    }));
const groups = new Map(), signatures = new Map(), parity = [], inventory = new Map();
const add = (fixture, layout, variant, metric, value) => {
    assert(Number.isFinite(value), `${fixture} ${variant} ${metric}`);
    const key = [ fixture, layout, variant, metric ].join('|');
    if (!groups.has(key))
        groups.set(key, []);
    groups.get(key).push(value);
};
for (const name of readdirSync(root)) {
    const match = name.match(/^(.*)-(control|pages|columns|optimized)-(\d+)-(off|single|spread)$/);
    if (!match)
        continue;
    const [, fixture, variant, trial, suffix] = match, dir = join(root, name);
    if (!variants.includes(variant))
        continue;
    const layout = suffix === 'off' ? root.match(/(single|spread)$/)?.[1] : suffix;
    assert(layout, 'Cohort name must end in single or spread');
    const item = fixture + '|' + layout;
    if (!inventory.has(item))
        inventory.set(item, new Set());
    inventory.get(item).add(variant + '|' + trial);
    assert.equal(readFileSync(join(dir, 'status'), 'utf8').trim(), '0', name);
    const log = readFileSync(join(dir, 'log'), 'utf8').split('\n');
    const frames = log.filter(l => l.startsWith('cold-frame ')).map(fields);
    const sources = log.filter(l => l.startsWith('cold-source ')).map(fields);
    assert.equal(frames.length, transitions ? 8 : 29, name + ': incomplete workload');
    assert.equal(sources.length, frames.length, name + ': incomplete source data');
    assert.equal(+frames[transitions ? 1 : 24].column, 1, name + ': wrong preview position');
    const sig = frames.map(
        (f, i) => [f.spine, f.column, f.columns, f.fingerprint, f.metadata, sources[i].wire]);
    const key = fixture + '|' + variant + '|' + layout;
    if (signatures.has(key))
        assert.deepEqual(sig, signatures.get(key), name + ': nondeterministic frames');
    else
        signatures.set(key, sig);
    const trace = readFileSync(join(dir, 'trace'), 'utf8').split('\n');
    const rendered = trace.filter(l => l.startsWith('wpe-perf-render ')).map(fields);
    assert.equal(rendered.length, frames.length, name + ': missing timing records');
    assert(rendered.every(r => r.success === '1'), name + ': failed render');
    assert(trace.some(l => l.startsWith('wpe-perf-dom ') && l.includes('phase=rollback') &&
                           l.includes('reused=1')),
           name + ': missing preview rollback');
    if (existsSync(join(dir, 'phases')))
        assert.equal(readdirSync(join(dir, 'phases')).length, 0, name + ': instrumented run');
    if (transitions) {
        assert.equal(+frames[0].spine, 3);
        assert.equal(+frames[0].column, 0);
        add(fixture, layout, variant, 'first-frame-ms', +frames[0].roundtrip_ms);
    }
    for (let i = 0; i < (transitions ? 0 : 24); i++) {
        const visit = Math.floor(i / 3), count = +frames[i].columns;
        const expected = visit < 4 ? (i % 3 === 1 ? 1 : 0) : (i % 3 === 1 ? count - 2 : count - 1);
        assert.equal(+frames[i].spine, visit % 4, name + ': wrong spine');
        assert.equal(+frames[i].column, expected, name + ': wrong requested position');
        const kind = i === 0  ? 'first-frame'
                     : i % 3  ? 'turn'
                     : i < 12 ? 'cross-first'
                              : 'cross-backward';
        add(fixture, layout, variant, kind + '-ms', +frames[i].roundtrip_ms);
    }
    for (const line of log.filter(l => l.startsWith('layout-action '))) {
        const a = fields(line);
        const metric = !transitions && a.name === 'orientation' ? 'margin-reset-and-orientation'
                       : !transitions && a.name === 'restore-layout'
                           ? 'orientation-and-font-restore'
                           : a.name;
        add(fixture, layout, variant, metric + '-ms', +a.roundtrip_ms);
    }
    const rollbacks =
        trace.filter(l => l.startsWith('wpe-perf-dom ') && l.includes('phase=rollback'))
            .map(fields);
    assert.equal(rollbacks.length, 1, name + ': missing rollback phase');
    add(fixture, layout, variant, 'rollback-bridge-ms',
        (+rollbacks[0].dom_end_us - +rollbacks[0].apply_us) / 1000);
    const cpu = log.find(l => l.startsWith('cold-summary '));
    const summary = log.find(l => l.startsWith('summary '));
    const steady = log.find(l => l.startsWith('sample ') && l.includes('stage=navigated '));
    assert(cpu && summary && steady, name + ': missing CPU or memory data');
    assert.equal(+fields(steady).members, 3, name + ': unexpected active process count');
    const s = fields(summary);
    assert.equal(s.status, '0');
    assert.equal(s.shutdown_members, '0');
    add(fixture, layout, variant, 'cpu-ms', +fields(cpu).child_cpu_ms);
    add(fixture, layout, variant, 'peak-pss-kib', +s.peak_pss_kib);
    add(fixture, layout, variant, 'steady-pss-kib', +fields(steady).pss_kib);
    add(fixture, layout, variant, 'min-headroom-kib', +s.min_mem_available_kib);
}
assert(groups.size, 'No complete cases');
for (const [item, cases] of inventory) {
    for (const variant of variants)
        for (const trial of ['1', '2', '3'])
            assert(cases.has(variant + '|' + trial),
                   item + ': missing ' + variant + ' trial ' + trial);
}
for (const [key, values] of groups) {
    if (key.endsWith('|first-frame-ms'))
        assert.equal(values.length, 3, key + ': incomplete trials');
}
for (const [key, pages] of signatures) {
    if (!key.includes('|pages|'))
        continue;
    const optimized = signatures.get(key.replace('|pages|', '|optimized|'));
    if (variants.includes('optimized')) {
        assert(optimized, key + ': missing optimized peer');
        assert.deepEqual(pages, optimized, key + ': optimized pixels/source changed');
    }
    const body = signatures.get(key.replace('|pages|', '|control|'));
    const columns = signatures.get(key.replace('|pages|', '|columns|'));
    parity.push({
        fixture : key,
        optimizedMatches : optimized ? JSON.stringify(pages) === JSON.stringify(optimized) : null,
        bodyMatches : JSON.stringify(body) === JSON.stringify(pages),
        columnsMatch : columns ? JSON.stringify(columns) === JSON.stringify(pages) : null
    });
}
const rows = [];
for (const [key, values] of groups) {
    const [fixture, layout, variant, metric] = key.split('|'),
                                     sorted = [...values ].sort((a, b) => a - b), n = sorted.length;
    rows.push({
        fixture,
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
for (const row of rows) {
    const control = rows.find(r => r.fixture === row.fixture && r.layout === row.layout &&
                                   r.metric === row.metric && r.variant === 'control');
    row.relative = control ? row.median / control.median : null;
}
writeFileSync(join(root, 'summary.json'), JSON.stringify({rows, parity}, null, 2) + '\n');
writeFileSync(join(root, 'summary.tsv'),
              'fixture\tlayout\tvariant\tmetric\tn\tmedian\tp95\trelative\n' +
                  rows.map(r => [r.fixture, r.layout, r.variant, r.metric, r.n, r.median.toFixed(3),
                                 r.p95.toFixed(3), r.relative?.toFixed(3)]
                                    .join('\t'))
                      .join('\n') +
                  '\n');
console.log(`${root}: completed, selected trials and deterministic pixels/source verified`);
