import assert from 'node:assert/strict';
import {readdirSync, readFileSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const root = process.argv[2];
assert(root, 'Pass a completed preview cohort');
const fields = l => Object.fromEntries(l.split(' ').slice(1).filter(t => t.includes('=')).map(t => {
    let i = t.indexOf('=');
    return [ t.slice(0, i), t.slice(i + 1) ];
}));
const scopes = [
    'FullLayout', 'StyleResolve', 'MediaQueries', 'PageStyle', 'PaginationSet', 'IntermediatePaint',
    'SnapshotPaint', 'PaginationBackground'
];
const rows = [];
let expected = null;
for (const name of readdirSync(root)) {
    const match = name.match(/^(.*)-(control|pages|columns)-(\d+)-(coarse|off|detail|fill|skip)$/);
    if (!match)
        continue;
    const [, fixture, variant, trial, mode] = match, path = join(root, name);
    assert.equal(readFileSync(join(path, 'status'), 'utf8').trim(), '0');
    const summaries = readFileSync(join(path, 'log'), 'utf8')
                          .split('\n')
                          .filter(l => l.startsWith('mode='))
                          .map(l => fields('summary ' + l));
    assert.equal(summaries.length, 3, 'Expected three fresh synthetic preview sessions');
    const signatures = summaries.map(s => [s.page0, s.page1]);
    if (expected)
        assert.deepEqual(signatures, expected, name + ': preview pixel mismatch');
    else
        expected = signatures;
    const trace = readFileSync(join(path, 'trace'), 'utf8').split('\n'), renders = new Map(),
          doms = new Map(), geometry = new Map();
    for (const line of trace) {
        const f = fields(line), key = f.pid + ':' + f.request;
        if (line.startsWith('wpe-perf-render '))
            renders.set(key, f);
        if (line.startsWith('wpe-perf-dom ')) {
            if (!doms.has(key))
                doms.set(key, []);
            doms.get(key).push(f);
        }
        if (line.startsWith('wpe-perf-geometry ') && f.phase === 'rollback')
            geometry.set(key, f);
    }
    let events = [];
    if (mode !== 'off')
        events
            = readFileSync(join(path, 'webkit.tsv'), 'utf8').trim().split('\n').slice(1).map(l => {
                  const [pid, event, nav, tid, depth, start, end, cpu, value] = l.split('\t');
                  return { event, start : +start, end : +end, cpu : +cpu };
              });
    let previews = 0;
    for (const [key, r] of renders) {
        assert.equal(r.success, '1');
        const phases = doms.get(key) || [], rollback = phases.find(p => p.phase === 'rollback');
        const row = {
            session : name,
            fixture,
            variant,
            trial : +trial,
            mode,
            kind : r.operation,
            render_ms : (+r.finished_us - +r.received_us) / 1000,
            dom_ms : phases.reduce((n, d) => n + (+d.dom_end_us - +d.dom_start_us) / 1000, 0),
            rollback_ms : rollback ? (+rollback.dom_end_us - +rollback.dom_start_us) / 1000 : 0
        };
        if (r.operation === 'preview') {
            ++previews;
            assert(rollback && rollback.reused === '1', name + ': preview rollback was not reused');
            const g = geometry.get(key);
            assert(g);
            for (const k of ['first_nodes', 'first_rects', 'first_batches', 'last_nodes',
                     'last_rects', 'last_batches', 'link_nodes', 'link_rects', 'links'])
                assert.equal(g[k], '0', name + ': rollback repeated source work');
        }
        if (mode !== 'off')
            for (const scope of scopes) {
                const selected = events.filter(
                    e => e.event === scope && e.start >= +r.received_us && e.end <= +r.finished_us);
                row[scope + '_count'] = selected.length;
                row[scope + '_cpu_ms'] = selected.reduce((n, e) => n + e.cpu / 1000, 0);
            }
        rows.push(row);
    }
    assert.equal(previews, 3, name + ': incomplete previews');
}
assert(rows.length, 'No preview sessions');
writeFileSync(join(root, 'operations.json'), JSON.stringify(rows));
const groups = new Map();
for (const row of rows) {
    const key = [ row.variant, row.mode, row.kind ].join('/');
    if (!groups.has(key))
        groups.set(key, []);
    groups.get(key).push(row);
}
console.log('cohort\tmetric\tn\tmedian\tp95');
for (const [key, group] of groups)
    for (const metric of ['render_ms', 'dom_ms', 'rollback_ms',
             ...scopes.flatMap(s => [s + '_count', s + '_cpu_ms'])]) {
        const a = group.map(r => r[metric]).filter(x => x !== undefined).sort((a, b) => a - b);
        if (!a.length)
            continue;
        console.log([
            key, metric, a.length, ((a[(a.length - 1) >> 1] + a[a.length >> 1]) / 2).toFixed(3),
            a[Math.ceil(a.length * .95) - 1].toFixed(3)
        ].join('\t'));
    }
console.error(
    'Synthetic preview fingerprints, reused rollback, zero rollback source scans and complete sessions verified.');
