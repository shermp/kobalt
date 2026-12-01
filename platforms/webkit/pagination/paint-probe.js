const cases = {
    opaque : '',
    dark : 'background:#171717;color:white;',
    transparent : 'background:transparent;',
    translucent : 'background:rgba(30,60,90,.35);',
    opacity : 'opacity:.5;',
    transform : 'transform:translate(23px,17px);',
    clip : 'clip-path:polygon(0 0,70% 0,70% 75%,0 75%);',
    legacyClip : 'position:absolute;clip:rect(0px,300px,400px,0px);',
    reflection : '-webkit-box-reflect:below 0px linear-gradient(transparent,black);',
    mask : '-webkit-mask-image:linear-gradient(black,transparent);',
    filter : 'filter:opacity(.5);',
    radius : 'border-radius:100px;',
    hidden : 'visibility:hidden;',
    blend : 'mix-blend-mode:multiply;',
    contain : 'contain:paint;',
    image : 'background-image:linear-gradient(#fff,#789);',
    textClip : '-webkit-background-clip:text;',
    short : 'height:40px;overflow:hidden;',
};
if (!(fixture in cases))
    throw new Error('Unknown paint fixture');
const root = document.documentElement;
root.id = `pag4-${fixture}-${step}`;
// Alternate paper and content so retained paints cannot pass using old pixels.
root.style.cssText = `margin:0;background:${step % 2 ? '#f1e6d2' : '#ffffff'};` + cases[fixture];
root.style.direction = direction;
document.body.style.cssText = 'margin:0;font:20px/24px serif;color:#123;';
document.body.innerHTML =
    Array
        .from({length : 4},
              (_, i) =>
                  `<section style="break-before:${i ? 'page' : 'auto'};height:${height - 45}px">` +
                  `<p style="margin:0;background:#ace">Paint ${step}, fragment ${i}</p>` +
                  '<p style="margin:0">' +
                  'Coverage '.repeat(12) + '</p></section>')
        .join('');
await document.fonts.ready;
const frame = () => new Promise(resolve => requestAnimationFrame(resolve));
await frame();
await frame();
const extent = root.scrollWidth;
const stride = (length + gap) * leaves;
const column = step % 2 ? Math.max(0, Math.ceil((extent + gap) / stride) - 1) : 0;
scrollTo(column * stride * (direction === 'rtl' ? -1 : 1), 0);
await frame();
await frame();
return JSON.stringify({
    fixture,
    step,
    extent,
    x : scrollX,
    y : scrollY,
    background : getComputedStyle(root).backgroundColor,
    opacity : getComputedStyle(root).opacity
});
