// Forma FW4 test adapter. The performance steps belong to eval/scenarios.json.
// Uses an authenticated SSH control socket; never stores credentials.
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {appendFileSync, mkdirSync, readFileSync, writeFileSync} from 'node:fs';
import {deflateSync, gunzipSync} from 'node:zlib';

const [socket, host, action, ...args] = process.argv.slice(2);
assert(socket?.startsWith('/') && /^[a-zA-Z0-9][a-zA-Z0-9_.@:-]+$/.test(host ?? ''),
       'Pass control socket and SSH host');
const start = () => spawn('ssh', [ '-T', '-S', socket, '-oBatchMode=yes', host ],
                          {stdio : [ 'pipe', 'pipe', 'pipe' ]});
const remote = script => new Promise((resolve, reject) => {
    const child = start(), out = [], err = [];
    child.stdout.on('data', b => out.push(b));
    child.stderr.on('data', b => err.push(b));
    child.on('error', reject);
    child.on('close', code => code === 0
                                  ? resolve(Buffer.concat(out))
                                  : reject(new Error(`SSH exit ${code}: ${Buffer.concat(err)}`)));
    child.stdin.end(`set -e\n${script}\nexit\n`);
});
const event = (type, code, value) => {
    const b = Buffer.alloc(16);
    b.writeUInt16LE(type, 8);
    b.writeUInt16LE(code, 10);
    b.writeInt32LE(value, 12);
    return b;
};
const printf = packets =>
    "printf '" +
    Buffer.concat(packets).reduce((s, b) => s + '\\' + b.toString(8).padStart(3, '0'), '') + "'";
const integer = s => {
    const n = Number(s);
    assert(Number.isInteger(n) && n >= 0 && n < 4096);
    return n;
};
const keyScript = code => {
    assert(code === 193 || code === 194, 'Only Forma page keys are admitted');
    return `${printf([ event(1, code, 1), event(0, 0, 0) ])} > /dev/input/event0\nusleep 90000\n${
        printf([ event(1, code, 0), event(0, 0, 0) ])} > /dev/input/event0`;
};
const tapScript = (x, y) => `${printf([
    event(3, 57, 1), event(3, 53, x), event(3, 54, y), event(3, 58, 56), event(3, 48, 12),
    event(1, 330, 1), event(0, 2, 0), event(0, 0, 0)
])} > /dev/input/event1\nusleep 90000\n${
    printf([
        event(3, 57, -1), event(1, 330, 0), event(0, 2, 0), event(0, 0, 0)
    ])} > /dev/input/event1`;
const crc32 = data => {
    let c = 0xffffffff;
    for (const b of data) {
        c ^= b;
        for (let i = 0; i < 8; i++)
            c = (c >>> 1) ^ ((c & 1) ? 0xedb88320 : 0);
    }
    return (c ^ 0xffffffff) >>> 0;
};
const chunk = (name, data) => {
    const t = Buffer.from(name), h = Buffer.alloc(4), c = Buffer.alloc(4);
    h.writeUInt32BE(data.length);
    c.writeUInt32BE(crc32(Buffer.concat([ t, data ])));
    return Buffer.concat([ h, t, data, c ]);
};
const captureFrame = async destination => {
    assert(destination, 'Pass fresh PNG destination');
    const raw = await remote(
        `cat /sys/class/graphics/fb0/virtual_size /sys/class/graphics/fb0/bits_per_pixel /sys/class/graphics/fb0/stride\npag3_frame=$(mktemp /tmp/kobalt-pag36-frame.XXXXXX)\ntrap 'rm -f "$pag3_frame"' EXIT\ndd if=/dev/fb0 of="$pag3_frame" bs=11059200 count=1 2>/dev/null\ngzip -1 -c "$pag3_frame"`);
    let pos = 0;
    const line = () => {
        const end = raw.indexOf(10, pos);
        assert(end >= 0);
        const value = raw.subarray(pos, end).toString();
        pos = end + 1;
        return value;
    };
    const [w, h] = line().split(',').map(Number), bits = +line(), stride = +line();
    assert.equal(bits, 32);
    const pixels = gunzipSync(raw.subarray(pos));
    assert.equal(pixels.length, stride * h);
    assert(stride >= w * 4);
    const rows = Buffer.alloc((w * 3 + 1) * h);
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++) {
            const a = y * stride + x * 4, b = y * (w * 3 + 1) + 1 + x * 3;
            rows[b] = pixels[a + 2];
            rows[b + 1] = pixels[a + 1];
            rows[b + 2] = pixels[a];
        }
    const header = Buffer.alloc(13);
    header.writeUInt32BE(w);
    header.writeUInt32BE(h, 4);
    header[8] = 8;
    header[9] = 2;
    writeFileSync(destination, Buffer.concat([
        Buffer.from('89504e470d0a1a0a', 'hex'), chunk('IHDR', header),
        chunk('IDAT', deflateSync(rows)), chunk('IEND', Buffer.alloc(0))
    ]),
                  {flag : 'wx'});
};
if (action === 'key')
    await remote(keyScript(integer(args[0])));
else if (action === 'tap')
    await remote(tapScript(integer(args[0]), integer(args[1])));
else if (action === 'capture')
    await captureFrame(args[0]);
else if (action === 'scenario' || action === 'trial') {
    const trial = action === 'trial';
    const [out, label, variant, layout, stage] = args;
    const id = trial ? 'webkit.pagination.turns' : (label || 'webkit.pagination.turns');
    if (trial) {
        assert(/^[a-z0-9-]+$/.test(label) &&
               [ 'control', 'pages', 'columns', 'optimized' ].includes(variant));
        assert([ 'single', 'spread' ].includes(layout) &&
               /^\/mnt\/onboard\/\.adds\/kobalt\/cache\/\.pag36-[a-z0-9-]+$/.test(stage));
    }
    assert(out);
    mkdirSync(out);
    const file = JSON.parse(readFileSync(new URL('../../eval/scenarios.json', import.meta.url)));
    const scenario = file.scenarios.find(s => s.id === id);
    assert(scenario && scenario.opt_in && scenario.book === 'opened');
    assert(scenario.steps.every(s => s.key === 'PageDown' || s.key === 'PageUp' ||
                                     s.event === 'page-turn-painted'));
    const child = start(), events = [], waiters = new Set(), samples = [];
    let pending = '', tailPid = 0;
    const wait = (predicate, from = 0) => {
        const found = events.slice(from).find(predicate);
        if (found)
            return Promise.resolve(found);
        return new Promise((resolve, reject) => {
            const waiter = {predicate, resolve, reject, timer : null};
            waiter.timer = setTimeout(() => {
                waiters.delete(waiter);
                reject(new Error('Timed out waiting for diagnostic condition'));
            }, 20000);
            waiters.add(waiter);
        });
    };
    child.stderr.on('data', b => appendFileSync(out + '/collector-stderr', b));
    child.stdout.on('data', b => {
        pending += b;
        for (;;) {
            const end = pending.indexOf('\n');
            if (end < 0)
                break;
            const line = pending.slice(0, end);
            pending = pending.slice(end + 1);
            if (line.startsWith('PAG3_TAIL_PID=')) {
                tailPid = +line.slice(14);
                continue;
            }
            let e;
            try {
                e = JSON.parse(line);
            } catch {
                continue;
            }
            events.push(e);
            appendFileSync(out + '/events.jsonl', line + '\n');
            for (const waiter of waiters)
                if (waiter.predicate(e)) {
                    clearTimeout(waiter.timer);
                    waiters.delete(waiter);
                    waiter.resolve(e);
                }
        }
    });
    child.stdin.end(
        'tail -n 1 -F /mnt/onboard/.adds/kobalt/diagnostics/events.jsonl &\npag3_tail=$!\nprintf "PAG3_TAIL_PID=%s\\n" "$pag3_tail"\nwait "$pag3_tail"\nexit\n');
    try {
        await wait(e => Number.isFinite(e.monotonic_ms));
        assert(tailPid > 0);
        let opening = null;
        if (trial) {
            await remote(
                `sh '${stage}/forma-live.sh' start '${stage}' '${label}' '${variant}' '${layout}'`);
            const token = events.length;
            await remote(tapScript(480, 789));
            opening = await wait(e => e.event === 'reader-shown', token);
            const active =
                JSON.parse(await remote('cat /mnt/onboard/.adds/kobalt/active-session.json'));
            assert.equal(active.book, 'file:///mnt/onboard/books/Kobalt-PAG3.6-Alice.epub',
                         'Unexpected active publication');
        }
        for (let repeat = 0; repeat < scenario.repeat; repeat++) {
            let input = null, token = 0;
            for (const step of scenario.steps) {
                if (step.key) {
                    token = events.length;
                    await remote(keyScript(step.key === 'PageDown' ? 194 : 193));
                    input = await wait(e => e.event === 'page-turn-input' && e.accepted, token);
                    assert.equal(input.direction, step.key === 'PageDown' ? 1 : -1,
                                 'Unexpected physical page-key mapping');
                } else {
                    const painted = await wait(e => e.event === step.event, token);
                    const paintStart = await wait(e => e.event === 'page-paint-start' &&
                                                       e.render_id === painted.render_id,
                                                  token);
                    const flush = await wait(e => e.event === 'operation-end' &&
                                                  e.operation === 'display-flush' &&
                                                  e.monotonic_ms >= paintStart.monotonic_ms,
                                             token);
                    samples.push({
                        repeat,
                        direction : input.direction,
                        input,
                        painted,
                        flush,
                        input_to_flush_ms : flush.monotonic_ms - input.monotonic_ms
                    });
                }
            }
        }
        if (trial) {
            await captureFrame(out + '/page.png');
            let token = events.length;
            await remote(tapScript(960, 719));
            await wait(e => e.event === 'panel-open' && e.panel === 'menu', token);
            token = events.length;
            await remote(tapScript(115, 1299));
            await wait(e => e.event === 'reader-hidden', token);
            await remote(`sh '${stage}/forma-live.sh' finish '${stage}' '${label}'`);
        }
        writeFileSync(
            out + '/samples.json',
            JSON.stringify({scenario : scenario.id, steps : scenario.steps, opening, samples}, null,
                           2) +
                '\n');
        console.log(`${out}: ${samples.length} input/paint/flush pairs`);
    } finally {
        for (const w of waiters) {
            clearTimeout(w.timer);
            w.reject(new Error('Collector stopped'));
        }
        waiters.clear();
        if (tailPid > 0)
            await remote(`if [ "$(cat /proc/${tailPid}/comm 2>/dev/null)" = tail ]; then kill ${
                             tailPid}; fi`)
                .catch(() => {});
        child.kill('SIGTERM');
    }
} else
    throw new Error(
        'Use key CODE, tap X Y, capture PNG, scenario OUT ID, or trial OUT LABEL VARIANT LAYOUT STAGE');
