// Export four admitted spine items to the existing flat-resource benchmark transport.
// Publisher markup/styles remain intact apart from local resource URL relocation.
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {existsSync, mkdirSync, readFileSync, writeFileSync} from 'node:fs';
import path from 'node:path';

const [epub, out, ...chapters] = process.argv.slice(2);
if (!epub || !out || chapters.length !== 4 || new Set(chapters).size !== 4 || existsSync(out))
    throw new Error('Pass EPUB, fresh output directory, and four ZIP spine paths');
const names = execFileSync('unzip', [ '-Z1', epub ], {encoding : 'utf8'}).trim().split('\n');
const opf = names.find(n => n.endsWith('.opf'));
if (!opf)
    throw new Error('No OPF');
const xml = execFileSync('unzip', [ '-p', epub, opf ], {encoding : 'utf8'});
const resources = [...xml.matchAll(/<item\s+([^>]+)>/g) ].map(m => {
    const attr = key => m[1].match(new RegExp(`\\b${key}=["']([^"']+)["']`))?.[1];
    return {
        source : path.posix.join(path.posix.dirname(opf), attr('href')),
        media : attr('media-type')
    };
});
if (chapters.some(c => !resources.some(r => r.source === c && r.media === 'application/xhtml+xml')))
    throw new Error('Select four XHTML spine resources');
const mapping = new Map(resources.map(
    r => [r.source, chapters.includes(r.source) ? `chapter${chapters.indexOf(r.source)}.xhtml`
                                                : path.posix.basename(r.source)]));
if (new Set(mapping.values()).size !== mapping.size || chapters.some(c => !mapping.has(c)) ||
    [...mapping.values() ].some(n => !/^[\w.-]+$/.test(n)))
    throw new Error('Unsupported or duplicate paths');
mkdirSync(out, {recursive : true});
const hash = data => createHash('sha256').update(data).digest('hex');
const records = [];
for (const r of resources) {
    let bytes = execFileSync('unzip', [ '-p', epub, r.source ], {maxBuffer : 16 * 1024 * 1024});
    const original = hash(bytes);
    if (/xhtml|css|svg/.test(r.media)) {
        const relocate = value => {
            if (/^(?:[a-z]+:|#|\/)/i.test(value))
                return value;
            const [file, fragment] = value.split('#');
            const target = mapping.get(path.posix.normalize(
                path.posix.join(path.posix.dirname(r.source), decodeURIComponent(file))));
            if (!target)
                return value;
            return target + (fragment === undefined ? '' : '#' + fragment);
        };
        let text = bytes.toString('utf8').replace(/\b(href|src)=(['"])(.*?)\2/g,
                                                  (_, attr, quote, url) =>
                                                      `${attr}=${quote}${relocate(url)}${quote}`);
        text = text.replace(/url\(\s*(['"]?)([^)'"\s]+)\1\s*\)/g,
                            (_, quote, url) => `url(${quote}${relocate(url)}${quote})`);
        bytes = Buffer.from(text);
    }
    const name = mapping.get(r.source);
    writeFileSync(path.join(out, name), bytes);
    records.push({...r, name, original, exported : hash(bytes)});
}
writeFileSync(path.join(out, 'resources.txt'), records.map(r => `${r.name} ${r.media}\n`).join(''));
writeFileSync(
    path.join(out, 'provenance.json'),
    JSON.stringify(
        {epub : path.basename(epub), sha256 : hash(readFileSync(epub)), chapters, records}, null,
        2) +
        '\n');
