import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {join} from 'node:path';
const root = process.argv[2];
assert(root, 'Pass build/pag3/pag34');
const fixtures = ['before-page','after-page','before-column','after-column','legacy','legacy-after','legacy-inside','inside','inside-page','widows','widows-last','left-right','nested','image','svg','table','fixed','positioned','positioned-partial','partial','page-style','flow'];
const variants = ['body','pages','columns'];
const read = (cohort, name) => {
    const path = join(root, cohort, name);
    assert.equal(readFileSync(path+'.trace','utf8'), '', path+': unexpected diagnostics');
    const rows=readFileSync(path+'.jsonl','utf8').trim().split('\n').map(JSON.parse);
    assert.equal(rows.length,10,path+': incomplete matrix');
    return rows;
};
const evidence = [], matrix={};
function check(rows,name,knownNested=false) {
    const alignment=[], restoration=[], countDisagreements=[];
    for(const [step,row] of rows.entries()) {
        assert.equal(row.step,step);
        const d=row.data;
        assert.equal(d.step,step);
        assert.equal(d.computedFont,step===7?'26px':'20px',name+': typography did not reflow');
        if(d.image) assert.deepEqual(d.image,[true,1600,1600],name+': publication image did not decode');
        if(d.restored===false) restoration.push(step);
        for(const s of d.samples) if(s.actual!==s.requested) alignment.push(step);
        if(!name.endsWith('-body')&&row.nativeCount!==d.pages) countDisagreements.push(step);
    }
    assert.equal(alignment.length,0,name+': whole spread did not align');
    if(knownNested) assert.deepEqual(restoration,[2,9],name+': update the known nested-source limitation');
    else assert.equal(restoration.length,0,name+': source restoration');
    evidence.push({name,alignment,restoration,countDisagreements});
}
for(const cohort of ['stock','fixed']) {
    matrix[cohort]={};
    for(const fixture of fixtures) for(const variant of variants) {
        const name=`${fixture}-ltr-${variant}`, rows=read(cohort,name);
        matrix[cohort][name]=rows;
        // The stock API has stale transitions; report those rather than claiming success.
        if(cohort==='fixed'||variant==='body') check(rows,cohort+'/'+name,fixture==='nested');
        else evidence.push({name:cohort+'/'+name,restoration:rows.filter(r=>r.data.restored===false).map(r=>r.step),alignment:rows.filter(r=>r.data.samples.some(s=>s.actual!==s.requested)).map(r=>r.step)});
        const d=rows[0].data;
        const forcedPage=variant==='pages';
        if(['before-page','after-page','legacy','legacy-after'].includes(fixture))
            assert.equal(d.markers.probe.page,forcedPage?1:0,name+': page break semantics');
        if(['before-column','after-column'].includes(fixture))
            assert.equal(d.markers.probe.page,forcedPage?0:1,name+': column break semantics');
        if(['inside','legacy-inside'].includes(fixture)) assert.equal(d.markers.probe.page,1,name+': avoid split');
        if(fixture==='inside-page') assert.equal(d.markers.probe.page,forcedPage?1:0,name+': avoid-page semantics');
        if(fixture==='left-right') {
            assert.equal(d.markers.left.page,forcedPage?1:0);
            assert.equal(d.markers.right.page,forcedPage?2:0);
        }
        if(fixture==='positioned') {assert.equal(d.pages,1);assert.equal(d.rawExtent,2637);}
        if(fixture==='positioned-partial') {assert.equal(d.pages,3);assert.equal(d.rawExtent,2637);if(forcedPage) assert.equal(rows[0].nativeCount,3);}
        if(fixture==='partial') {assert.equal(d.pages,3);assert.equal(d.markers.probe.page,2);}
        if(fixture==='nested'&&variant!=='body') {assert.equal(rows[0].nativeCount,1);assert(d.pages>1,'Nested visual content must remain distinguishable from outer fragments');}
        if(fixture==='page-style') {assert.equal(d.markers.probe.page,0);assert.equal(d.markers.probe.rect[0],0);}
        if(fixture==='fixed') for(const row of rows) for(const s of row.data.samples) assert.deepEqual(s.fixed[0].slice(0,2),[11,43],name+': fixed content moved');
    }
}
// Compare reflow against the body control, retaining the table-specific difference.
for(const fixture of fixtures) {
    const a=matrix.fixed[`${fixture}-ltr-body`], c=matrix.fixed[`${fixture}-ltr-columns`];
    const differences=[];
    for(const [step,row] of a.entries()) {
        const geometry=JSON.stringify(row.data.normalFragments)!==JSON.stringify(c[step].data.normalFragments);
        const pixels=row.snapshot!==c[step].snapshot;
        if(geometry||pixels) differences.push({step,geometry,pixels});
        if(fixture!=='table'||step===0) {
            assert(!geometry,fixture+': column geometry after reflow');
            assert(!pixels,fixture+': column pixels after reflow');
        }
    }
    if(fixture==='table') assert(differences.length>0,'Update table reflow parity finding');
    evidence.push({name:'column-parity/'+fixture,differences});
}
for(const fixture of ['flow','nested','partial','positioned-partial']) for(const direction of ['rtl','vertical-rl','vertical-lr']) for(const variant of variants) {
    const name=`${fixture}-${direction}-${variant}`;
    // Extended vertical/nested cases document limits and retain the exact failing configurations.
    const rows=read('directions-fixed',name);
    const alignment=rows.filter(r=>r.data.samples.some(s=>s.actual!==s.requested)).map(r=>r.step);
    const restoration=rows.filter(r=>r.data.restored===false).map(r=>r.step);
    assert.deepEqual(alignment,[],name+': directional spread alignment');
    assert.deepEqual(restoration,fixture==='nested'&&direction.startsWith('vertical')?[9]:[],name+': directional source restoration');
    evidence.push({name:'directions/'+name,alignment,restoration});
}
for(const fixture of ['fixed','flow']) for(const direction of ['ltr','rtl','vertical-rl','vertical-lr']) for(const variant of variants) {
    const name=`${fixture}-${direction}-${variant}`, rows=read('spreads-fixed',name);
    for(const row of rows) {
        const d=row.data;
        assert.notEqual(d.restored,false,name+': spread source');
        assert(d.samples.every(s=>s.actual===s.requested),name+': spread alignment');
        if(fixture==='fixed'&&direction!=='vertical-lr') {
            assert.equal(d.logicalPages,row.step===9?5:9,name+': stale fixed layout');
            const expected=row.step===9?5:9;
            assert.equal(new Set(d.samples.flatMap(s=>s.links.map(l=>l[0]))).size,expected,name+': omitted leaf');
            assert(d.samples.every(s=>s.first[1]>=0),name+': blank navigation target');
        }
    }
}
for(const fixture of ['widows','widows-last']) for(const variant of variants) {
    const name=`${fixture}-ltr-${variant}`, rows=read('widows-computed',name);
    for(const row of rows) assert.deepEqual(row.data.widowStyles,[['3','3']],name+': widow/orphan cascade');
    const lines=rows[0].data.textFragments.slice(1);
    assert.deepEqual([lines.filter(l=>l.page===0).length,lines.filter(l=>l.page===1).length],fixture==='widows'?[2,5]:[4,3],name+': update observed line distribution');
}
assert.equal(readFileSync(join(root,'probe-asan.trace'),'utf8'),'','Probe sanitizer diagnostics');
assert.equal(readFileSync(join(root,'probe-asan.jsonl'),'utf8').trim().split('\n').length,10);
console.log('Publisher break semantics, images, overflow classification, reflow and fixed native spread transitions verified.');
console.log('Nested-source and vertical limits are recorded explicitly; native counts remain non-authoritative.');
console.log(JSON.stringify(evidence,null,2));
