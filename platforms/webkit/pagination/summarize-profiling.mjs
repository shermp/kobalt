import assert from 'node:assert/strict';
import {readdirSync, readFileSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const root = process.argv[2];
assert(root, 'Pass a completed profiling cohort');
const fields
    = line => Object.fromEntries(line.split(' ').slice(1).filter(t => t.includes('=')).map(t => {
          const i = t.indexOf('=');
          return [ t.slice(0, i), t.slice(i + 1) ];
      }));
const median = a => {
    assert(a.length);
    const b = [...a ].sort((a, b) => a - b);
    return (b[(b.length - 1) >> 1] + b[b.length >> 1]) / 2;
};
const p95 = a => [...a].sort((a, b) => a - b)[Math.ceil(a.length * .95) - 1];
const scopes = [
    'FrameLayout', 'XHTMLInput', 'SchemeData', 'StyleResolve', 'MediaQueries', 'PageStyle',
    'PaginationSet', 'FullLayout', 'SubtreeLayout', 'MulticolLayout', 'ColumnHeight',
    'PaginationRelayout', 'IntermediatePaint', 'SnapshotPaint', 'Snapshot', 'ImageDecode',
    'RenderTreeCommit', 'CSSParse', 'PaginationBackground'
];
const groups = new Map(), parity = new Map(), operations = [], sessions = [];
for (const name of readdirSync(root)) {
    const match = name.match(/^(.*)-(control|pages|columns)-(\d+)-(off|coarse|detail|fill|skip)$/);
    if (!match)
        continue;
    const [, fixture, variant, trial, mode] = match, path = join(root, name);
    assert.equal(readFileSync(join(path, 'status'), 'utf8').trim(), '0', name + ': failed session');
    const log = readFileSync(join(path, 'log'), 'utf8').trim().split('\n');
    const frames = log.filter(l => l.startsWith('cold-frame ')).map(fields);
    const sources = log.filter(l => l.startsWith('cold-source ')).map(fields);
    assert.equal(frames.length, 24, name + ': missing frames');
    assert.equal(sources.length, 24, name + ': missing source metadata');
    const signatures = frames.map(
        (f, i) => [f.spine, f.column, f.columns, f.fingerprint, f.metadata, sources[i].wire]);
    if (parity.has(fixture))
        assert.deepEqual(signatures, parity.get(fixture), name + ': frame or source mismatch');
    else
        parity.set(fixture, signatures);
    const trace = readFileSync(join(path, 'trace'), 'utf8').trim().split('\n');
    const renders = new Map(), doms = new Map(), navs = new Map();
    for (const line of trace) {
        const f = fields(line), key = f.pid + ':' + f.request;
        if (line.startsWith('wpe-perf-render ')) {
            assert.equal(f.success, '1', name + ': render failed');
            renders.set(key, f);
        }
        if (line.startsWith('wpe-perf-dom ')) {
            if (!doms.has(key))
                doms.set(key, []);
            doms.get(key).push(f);
        }
        if (line.startsWith('wpe-perf-navigation '))
            navs.set(key, f);
    }
    let events = [];
    if (mode !== 'off') {
        const lines = readFileSync(join(path, 'webkit.tsv'), 'utf8').trim().split('\n');
        assert.equal(lines.shift(),
            'process\tevent\tnavigation\tthread\tdepth\tstart_us\tend_us\tcpu_or_detail_elapsed_us\tvalue');
        events = lines.map(l => {
            const [process, event, navigation, thread, depth, start, end, cpu, value]
                = l.split('\t');
            return {
                process,
                event,
                navigation : +navigation,
                thread,
                depth : +depth,
                start : +start,
                end : +end,
                cpu : +cpu,
                value : +value
            };
        });
        assert(events.length > 0 && events.length < 8192, name + ': incomplete phase buffer');
        assert.equal(events.filter(e => e.event === 'ProcessReady').length, 1);
        assert.equal(events.filter(e => e.event === 'SnapshotPaint').length, 24,
            name + ': incomplete snapshot trace');
    }
    for (const [i, frame] of frames.entries()) {
        const key = frame.pid + ':' + frame.request, r = renders.get(key), dom = doms.get(key);
        assert(r && dom?.length, name + ': missing renderer phase');
        const start = +r.received_us, end = +r.finished_us;
        assert(start < end);
        const kind = i === 0 ? 'open'
            : i % 3          ? 'turn'
            : i === 12       ? 'wrap'
            : i < 12         ? 'cross-first'
                             : 'cross-backward';
        const sample = {
            session : name,
            fixture,
            variant,
            trial : +trial,
            mode,
            kind,
            request : +frame.request,
            roundtrip_ms : +frame.roundtrip_ms,
            render_ms : (end - start) / 1000,
            dom_ms : dom.reduce((n, d) => n + (+d.dom_end_us - +d.dom_start_us) / 1000, 0),
            snapshot_ms :
                dom.reduce((n, d) => n + (+d.snapshot_end_us - +d.snapshot_start_us) / 1000, 0),
            source_ms : dom.reduce((n, d) => n + (+d.source_start_us + +d.source_end_us) / 1000, 0),
            scroll_ms : dom.reduce((n, d) => n + (+d.scroll_us) / 1000, 0)
        };
        const nav = navs.get(key);
        if (nav)
            sample.load_ms = (+nav.load_finish_us - +nav.load_start_us) / 1000;
        const included = events.filter(e => e.start >= start && e.end <= end);
        if (mode !== 'off')
            for (const scope of scopes) {
                const selected = included.filter(e => e.event === scope);
                sample[scope + '_count'] = selected.length;
                sample[scope + '_cpu_ms'] = selected.reduce((n, e) => n + e.cpu / 1000, 0);
            }
        if (mode === 'detail')
            for (const scope of ['InlineLayout', 'LinePagination', 'WidowRestart', 'TextWidth',
                     'FontSelection', 'HarfBuzz']) {
                const selected = included.filter(e => e.event === scope);
                sample[scope + '_calls'] = selected.reduce((n, e) => n + e.value, 0);
                sample[scope + '_elapsed_ms'] = selected.reduce((n, e) => n + e.cpu / 1000, 0);
            }
        operations.push(sample);
        const group = [ fixture, variant, mode, kind ].join('/');
        if (!groups.has(group))
            groups.set(group, []);
        groups.get(group).push(sample);
    }
    const cpu = log.filter(l => l.startsWith('cold-summary ')).map(fields);
    assert.equal(cpu.length, 1);
    const pss = log.filter(l => l.startsWith('sample ')).map(fields).map(f => +f.pss_kib / 1024);
    sessions.push({
        name,
        fixture,
        variant,
        mode,
        trial : +trial,
        cpu_ms : +cpu[0].child_cpu_ms,
        peak_pss_mib : Math.max(...pss)
    });
}
assert(operations.length, 'No completed profiling cases');
writeFileSync(join(root, 'operations.json'), JSON.stringify(operations));
writeFileSync(join(root, 'sessions.json'), JSON.stringify(sessions, null, 2));
const columns = [
    'roundtrip_ms', 'render_ms', 'dom_ms', 'source_ms', 'scroll_ms', 'snapshot_ms',
    ...scopes.flatMap(s => [s + '_count', s + '_cpu_ms']),
    ...['InlineLayout', 'LinePagination', 'WidowRestart', 'TextWidth', 'FontSelection', 'HarfBuzz']
        .flatMap(s => [s + '_calls', s + '_elapsed_ms'])
];
console.log('cohort\tmetric\tn\tmedian\tp95');
for (const [key, rows] of groups)
    for (const column of columns) {
        const values = rows.map(r => r[column]).filter(v => v !== undefined);
        if (values.length)
            console.log([
                key, column, values.length, median(values).toFixed(3), p95(values).toFixed(3)
            ].join('\t'));
    }
console.error(`Verified complete sessions and identical frame/source signatures across ${
    sessions
        .length} cases. CPU scopes are inclusive; detail elapsed aggregates are not thread CPU.`);
