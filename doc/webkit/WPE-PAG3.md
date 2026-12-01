# PAG3 native WebKit pagination investigation

## Scope and status

PAG3.0 uses rebased `feature/webkit-snapshot-engine` commit `649a2d1b`
in experimental branch `feature/webkit-pag3`. PAG3.0 was approved and
committed as `e4523b13`. PAG3.1 was approved and committed as `e388b398`.
PAG3.2 was approved and committed as `64e8016d`; PAG3.3 as `391460a7`.
PAG3.4 was approved and committed as `71d1ff80`; PAG3.5 as `69809669`.
PAG3.6 was approved and committed as `06713421`; PAG3.7 as `0f9f5dbf`.
The investigation is complete. Production adoption proceeds through
[the PAG4 milestones](WPE-PAG4.md). The user authorized unattended Forma
testing, including SSH and physical input injection.

The control retains body multicolumn pagination. The opt-in
`KOBALT_WPE_NATIVE_PAGINATION_EXPERIMENT` build uses viewport pagination
with either page-break or column-break semantics. Both keep the single
WebView, DOM source navigation, resource service, snapshots and shared
frame pool. This is an investigation, not a production adoption decision.

## PAG3.7 architectural recommendation

Recommend **option 2: native pagination with targeted WebKit fixes and the
zero-gap paint optimization**, using page-break semantics. It is the better
foundation for the experimental WebKit reader because it honors publisher
page breaks and exposes the correct paged media query without recreating
those mechanisms in Kobalt. This recommends an implementation direction;
it does not approve a production default or resolve every correctness gap.

Unmodified native pagination is unsuitable: changing page length can retain
stale fragments, and its redundant background fill imposes a substantial
Forma cost. Body multicolumn remains the measured control, but retaining it
as the production mechanism would require additional work to emulate the
publisher page semantics already provided by WebCore. Do not ship a permanent
body/native selector or silently fall back to body columns for spreads.

### Requirements and remaining ownership

| Requirement | Body multicolumn | Native pagination and adoption implication |
| --- | --- | --- |
| CSS media queries | Reports `overflow-block: scroll` despite the reader's paged presentation | Reports `paged`, keeps `screen`, and reevaluates on mode/viewport changes. Verified on native Linux; the complete media matrix still needs target validation. |
| CSS Paged Media | Screen `@page` rules have no effect | Same stock limitation. The static margin proof is insufficient for production; native pagination is not full Paged Media support. |
| Configurable margins | Viewport insets work; repeated body padding is mechanism-specific | Prefer viewport insets and offset snapshots. Per-leaf asymmetric spread margins remain unproved. |
| Multiple-page spreads | Needs column width/gap and physical-axis CSS | Native page length/gap remove those body overrides, but spread grouping, signed stride, incomplete-spread alignment and chapter alignment remain Kobalt responsibilities. Requires fragment invalidation fix. |
| Publisher page breaks | Ignores explicit page breaks and forced left/right breaks | Honors the tested modern/legacy page breaks, `avoid-page` and alternating breaks. Blank leaves can be intentional, as in Alice. |
| Widows and orphans | Tested widow constraint works; orphan constraint fails | Same measured limit; native is not a solution for the orphan failure. |
| RTL and vertical writing | RTL works in tested cases; vertical progression needs body-axis adjustments | Patched fixed RTL and `vertical-rl` coverage works. `vertical-lr` remains irregular; neither mechanism establishes general vertical support. |
| Typography reflow | Preserves ordinary tested positions; nested/table cases remain limited | Patched ordinary font/margin/orientation reflows pass, including the isolated device runs. Preserve known nested source and table geometry/paint failures as blockers for the affected content. |
| Source-position stability | Uses DOM anchors and resolution | Retain the same anchors, layout generations and restoration checks. Native fragment indices do not replace stable source positions. |
| Exact page counting | DOM extent can invent blank targets from positioned overflow | Cached native count lacks layout identity and omits readable nested overflow. Neither is authoritative for arbitrary publications. Define readable-content/forced-blank policy before claiming exact whole-book counts. |
| Background pagination | Needs scheduling, layout identity and invalidation | No demonstrated simplification. The single-WebView architecture must preserve the confirmed reading state and prioritize turns; this investigation implements no production background counting. |
| Selection and annotation geometry | Uses DOM word/range queries | Keep those queries and central coordinate translation. Tested horizontal geometry and viewport insets pass; native count APIs provide no replacement. |
| Appearance previews | Candidate state and rollback are required | Retain candidate/confirmed state, resource and frame ownership, freshness barriers and rollback. Native layout does not supply application preview isolation. |
| Application complexity | Body dimensions/column declarations plus common bridge | Removes body column styling and its vertical-axis override. It does not remove the resource service, DOM source scans, transport, frame pool, navigation or refresh logic. Net simplification is modest. |
| WebKit maintenance | No native-pagination patches required | Carry the thin GLib API, fragment invalidation fix and narrowly guarded paint optimization. Recheck each against every WebKit update; exclude profiling and page-style proof patches from production. |
| Performance | Live Forma Alice control: 234 ms single, 246 ms spread median paint | Optimized native pages: 244 ms single, 368 ms spread. Single-page cost is about 4% above control; gapped-spread cost is about 50% above control. Other fixtures/crossings/reflows remain separate workloads in PAG3.6. |
| Memory | Comparable renderer-tree footprint | No consistent memory saving. Physical publication cohorts reach 132.9 MiB sampled peak PSS; emulator memory is not a device budget. |

The performance result supports the single-page direction on this Forma;
it does not establish a universal latency budget or acceptable spread cost.
A production spread rollout needs either explicit acceptance of the measured
cost or a separately justified optimization with the same output checks.
The zero-gap proof covers opaque reader paper, including themed captures;
transparent roots and other compositing configurations remain unverified.
Keep the fill for nonzero gaps and unknown fragment geometry. Avoid extending
this paint shortcut to those cases on the strength of single-page timings.

### Margins and production CSS scope

Use independent viewport-managed outer insets, keeping the reader body and
content rectangles distinct. Paint the leased snapshot directly at its offset;
translate input and returned geometry once in BookClient. Carry body dimensions
through reader frames, damage unions, refresh and thumbnail scaling. Keep paper,
headers and footers in the existing compositor. This separates user outer
margins from publisher body-margin normalization and adds no image copy.

For initial spreads, support a uniform outer rectangle and an explicit interleaf
gap. Do not label that gap as independently configurable inner/outer page margins.
Mirrored per-leaf margins need a separate demonstrated design. Do not promote
the static `@page` margin experiment: live style changes remain stale, and its
LTR automatic-page proof does not provide asymmetric or variable page geometry.

Support the verified screen/paged media queries and native page fragmentation
semantics. Do not promise production CSS Paged Media page boxes: `@page` size,
margins, named pages, `:first`/`:left`/`:right`/`:blank`, page counters and margin
boxes are outside the supported screen contract. Leave them to WebKit's ordinary
parsing behavior without enabling the proof patch or switching to print media.
Reader header/footer and progress labels remain application features. Document
the widow/orphan and writing-mode limits rather than claiming specification
conformance from accepted CSS declarations.

### Adoption work after approval

1. Promote only the GLib API and fragment-invalidation fix into the selected
   WebKit dependency recipe. Replace the paint experiment's process environment
   switch with an explicitly owned reader configuration or a proved WebCore
   condition that preserves transparent-root and gap behavior. Retain the narrow
   optimization only after its opaque-paper precondition is enforced. Keep Qt
   SDK production in kobuild and WebKit as an application dependency.
2. Select native page semantics in the retained renderer. Remove the production
   body-column branch and experimental semantics selectors once the native path
   passes acceptance; retain frozen control binaries and evidence for comparison.
   Keep source navigation, DOM geometry and final-extent alignment until a
   separately validated replacement exists. Do not substitute `pageCount()`.
3. Integrate the viewport/body distinction and spread grouping through the real
   reader, including layout-generation invalidation, previews, links, annotations,
   damage and thumbnails. Equal integer leaf geometry is the measured case;
   decide and test odd widths/fractional leaves before exposing arbitrary gaps.
   Preserve main-thread nonblocking behavior and the current transport/barriers.
4. Resolve or explicitly bound the nested-overflow/source, table-reflow,
   orphan and `vertical-lr` failures before claiming those capabilities. Specify
   reading-page policy for positioned content and forced blanks. Exact background
   counts, persistent pagination caches and full appearance controls remain
   separate work; do not hide these limits behind an exact-count label.
5. Run the full correctness/media and real-client geometry matrices against the
   final packaged SDK, then the appropriate application, Qt 5 and device checks.
   Repeat matched physical single/spread, preview, font, margin and orientation
   measurements after integration, including transparent/background rejection
   controls and owned-file restoration. Obtain spread-cost acceptance or a new
   measured fix before enabling spreads by default. Review cache compatibility
   for the final dependency identity; invalidate only disposable layout caches.

The patch burden is bounded but real: the API exposes existing WebKit behavior,
the invalidation patch repairs a reproduced defect, and the paint patch affects
a hot rendering path. Preserve their independent regression cases and propose
upstream fixes where appropriate; rebase against the pinned source rather than
assuming future WebKit versions behave identically. Reproducing page semantics
in application CSS/JavaScript would add another fragmentation policy without
solving counts, source geometry or the shared correctness limits.

PAG3.7 changes only this assessment. It reuses the verified PAG3.0–PAG3.6
experiments and sealed raw evidence; no build, timing rerun or further device
mutation is needed for the recommendation. The approved recommendation is
implemented through the separately reviewed [PAG4 milestones](WPE-PAG4.md).

## Recovered inputs

The preserved PAG1/PAG2 evidence archive is copied to
`build/pag3/recovered/pag-evidence.tar.gz` and unpacked alongside it.
Its SHA-256 is
`06eccfe11e38a535cd6105f68a16c1d261c97155c0afdf7851c5133fc60bf09e`.
It contains the renderer diffs, fixtures, geometry probe, reproduction
instructions, raw geometry, correctness logs and timing tables.
The earlier experiments used `e418916e` before the reader rebase.

The private PAG2 runtime copies were recovered without rebuilding WebKit.
Both treatments on each architecture load the same patched library:

| Runtime | Library SHA-256 |
| --- | --- |
| Native Linux | `a0e407852940b577dcb5f4ba7eb716c97ca4efb5f1101e649b7576bbeab8a7b3` |
| FW4 ARM, including emulated subprocesses | `782e20278fbff5b1f278b719d0fe8c497d2b69db116edde2abd7ff511971f850` |

WPE WebKit is pinned at 2.54.2, archive SHA-256
`f3284e19e47fcb5ac8c63c2e1c113dbd65b2423eb8a545f5b345707829004f56`.
Native WebKit is Release `-O1 -DNDEBUG` with JIT. FW4 WebKit is Release
`-O2 -DNDEBUG`, C-loop, without JIT. New standalone executables use
Release `-O1 -DNDEBUG` in all comparison arms. GCC 13's `-O3` build of
the existing retained fixture triggers an array-bounds diagnostic; the
explicit `-O1` build avoids it without changing unrelated fixture code.
Native and emulator measurements are separate cohorts.

The GLib API patch is unchanged from PAG2. It adds a combined setter
forwarding `setPageLength`, `setGapBetweenPages`,
`setPaginationBehavesLikeColumns` and `setPaginationMode`, plus a cached
`pageCount` getter. No WebCore or IPC changes were made.
`KOBALT_WEBKIT_PAGINATION_EXPERIMENT=ON` includes the patch in the FW4
configure recipe and its content identity. It remains off by default.

## Comparable renderers

The only reader CSS difference removes the body's explicit dimensions
and multicolumn properties for the native treatment. Font size, margin
normalization, image limits, CSP, software-rendering settings and document
resources are shared. The bridge detects the physical progression direction
from computed writing mode, retries once when it changes, and otherwise
retains the source and link algorithms and snapshot freshness barriers.
This does not establish general vertical-writing support in the reader.

| Setting | Baseline value |
| --- | --- |
| Viewport | 1440 × 1920 CSS pixels |
| Text | 24 px; identical fixture/font resources |
| Native page length | Automatic, zero; explicit viewport width also available |
| Native gap | Zero |
| Appearance timing | `KOBALT_WPE_EARLY_APPEARANCE=text` |
| Source batching | Both cold-source switches enabled |
| Image readiness | All images |
| Cold visible-link optimization | Disabled |
| Phase instrumentation | `KOBALT_WPE_PERF=1`, nonblocking FIFO collector |
| Pagination diagnostic trace | Enabled for correctness, disabled for performance |
| Final-page padding | Enabled in both treatments |

`KOBALT_WPE_PAGINATION_COLUMNS=1` selects column breaks; unset or zero
selects page breaks. `KOBALT_WPE_PAGINATION_LENGTH=auto` selects automatic
length; otherwise the renderer supplies the viewport width.
`KOBALT_WPE_PAGINATION_PAD=0` explicitly disables the workaround;
padding defaults on. `KOBALT_WPE_PAGINATION_TRACE=1` records the proxy
count, pre-padding extent, padded extent, and requested/actual scroll.
These switches are experimental, not saved appearance preferences.

Cache compatibility was reviewed: these alternate standalone renderers
use no persistent pagination cache, and do not change Blaze's parsed or
rendered cache formats. Production defaults remain body columns.

## PAG3.0 correctness

The retained-renderer checks exercise first traversal, forward/backward
same-spine turns, revisits at the final column, RTL, links, images and
positioned overflow. The standalone geometry probe deliberately omits
trailing padding and measures actual fragment rectangles and scroll limits.
It loads the current reader styles, rather than depending on archived
renderer source at runtime.

On the forced-page fixture, native page-break semantics put the three
markers at X = 0, 1440 and 2880. Body columns and native column semantics
leave them at Y = 0, 28 and 56 on one page. This reproduces the publisher
page-break distinction.

The positioned-overflow fixture still has DOM extent 3200 px. Its last
DOM-derived page requires X = 2880, but unpadded scrolling stops at 1760.
The native page count is one in page mode. With trailing padding the
extent becomes 4320, and X = 2880 is reached. The LTR and RTL unpadded
renderer runs fail as expected; their padded counterparts pass in all
three modes. Native column mode reports two pages on the LTR geometry
probe, also disagreeing with the three pages inferred from visual extent.
A genuine partial-page fixture reaches its final page without padding.

These results preserve the existing workaround and DOM-derived navigation.
They do not prove that visual overflow should be counted as reading pages;
PAG3.4 below distinguishes overflow from actual fragmented content.

## Baseline performance

The flowing-content cohort matches page counts, frame fingerprints and
serialized source metadata across all three implementations, on both
architectures, in every measured session. Times below are median / p95
milliseconds. Median averages the middle pair for even cohorts; p95 uses
nearest rank. There are nine first-traversal crossings and 48 same-spine turns
per cell. Opens and session CPU have three observations; crossing p95 is
the sample maximum. Native means the API with page-break semantics.

| Platform | Workload | Body crossing | Native crossing | Body turn | Native turn | Session CPU change |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Linux x86-64 | short | 40.4 / 44.2 | 40.4 / 42.7 | 23.7 / 26.3 | 23.0 / 26.3 | +5.2% |
| Linux x86-64 | long | 56.4 / 58.3 | 56.9 / 61.1 | 23.7 / 25.2 | 23.8 / 35.5 | +3.9% |
| Linux x86-64 | images | 73.4 / 87.7 | 73.5 / 89.1 | 23.6 / 25.6 | 23.5 / 24.7 | +3.9% |
| Cortex-A9 QEMU | short | 73.1 / 157.6 | 95.4 / 180.5 | 39.6 / 46.6 | 51.3 / 61.0 | +15.6% |
| Cortex-A9 QEMU | long | 318.4 / 452.1 | 337.0 / 359.6 | 96.6 / 124.0 | 118.9 / 147.7 | +7.4% |
| Cortex-A9 QEMU | images | 219.5 / 285.1 | 239.8 / 331.6 | 37.5 / 47.0 | 53.4 / 63.3 | +16.0% |

On Cortex-A9, native page semantics increase median cold crossings by
5.8–30.6%, same-spine turns by 23.1–42.2%, and session CPU by 7.4–16.0%.
Column semantics increase those medians by 9.0–29.3%, 23.2–41.5%, and
6.9–15.8%, respectively. This reproduces the earlier direction of the
emulated regression with matched output. It does not identify its cause.
Native Linux page-mode crossing medians stay within 1% of control;
turn medians change by −3.0% to +0.2%, while session CPU rises 3.9–5.2%.

Largest sampled PSS is broadly similar between mechanisms. On the long
fixture it is 186.0 / 182.7 / 190.2 MiB natively and
332.1 / 330.5 / 330.7 MiB under QEMU, for body / pages / columns.
These small cohorts do not establish a memory advantage.

Full absolute open, crossing, backward-revisit, turn, CPU and peak-PSS
results are in `build/pag3/results/performance-native.tsv` and
`performance-arm.tsv`. Per-session `.log` and `.trace` files and parity
validation records are preserved alongside them. The authored-break
cohorts have separate TSV and parity records; page mode deliberately
differs there, while column mode matches the body-column control.

The runner rotates control, native pages and native columns across three
fresh sessions per workload. It uses short text, long text and images
from the recovered corpus. The primary overhead cohort uses `short-flow`,
`long-flow` and `images-flow`, private copies removing only the authored
`style="break-before:column"` attributes. The original authored-break
cohort is preserved separately under `performance-authored-native/` and
`performance-authored-arm/`. Native page semantics ignore those column
breaks: the image book changes from eight to four pages, so those original
page-mode timings do not isolate implementation overhead. Each session has four first-traversal spine
loads followed by four revisits that start at the final column. Initial
open and wraparound are excluded from crossing cohorts. Same-spine
forward and backward turns are pooled. The result reader checks complete
sessions and requires native column semantics to match the control's frame
fingerprints and serialized page/source metadata. It reports page-mode
match counts separately before printing median and nearest-rank p95.

Child CPU is whole-session CPU; peak PSS is the largest sampled renderer
tree total. QEMU CPU and PSS include translation overhead. OS page caches
remain enabled. Small samples, particularly opens, do not establish tail
latency. These standalone numbers do not measure input-to-painted latency
or establish Forma performance.

## Pinned WebCore trace

Paths below are relative to the pinned WebKit source, recovered locally at
`build/pag3/runtime/native/sources/wpewebkit/`.

| Mechanism | Source and implication |
| --- | --- |
| UI configuration | `Source/WebKit/UIProcess/WebPageProxy.cpp`, `setPaginationMode`, `setPageLength`, `setGapBetweenPages`, `setPaginationBehavesLikeColumns`: unchanged values return before sending IPC. Adding host-side caching is not yet justified. |
| Web process configuration | `Source/WebKit/WebProcess/WebPage/WebPage.cpp`, corresponding setters: update `Pagination` and call `Page::setPagination`. |
| Style invalidation | `Source/WebCore/page/Page.cpp`, `setPagination`: equality guard, then `setNeedsRecalcStyleInAllFrames`. A changed setting may invalidate style; unchanged calls do not prove extra layout work. |
| Root column layout | `Source/WebCore/style/StyleAdjuster.cpp`, `adjustColumnStylesForPaginationMode`; `rendering/RenderView.cpp` and `RenderMultiColumnSet.cpp`: native pagination uses multicolumn fragmentation at the render root, with page-length constraints. |
| Break semantics | `Source/WebCore/rendering/RenderMultiColumnFlow.cpp`, `shouldCheckColumnBreaks`: a RenderView-owned flow uses `pagination().behavesLikeColumns`; nested ordinary multicolumn flows retain column semantics. |
| Media feature | `Source/WebCore/css/query/MediaQueryFeatures.cpp`, `overflowBlockFeatureSchema`: `paged` matches print media or a paginated frame view. This is source evidence, not the PAG3.1 dynamic support matrix. |
| Count calculation | `Source/WebCore/rendering/RenderView.cpp`, `pageCount`: first multicolumn set's `columnCount`, not DOM scroll width or visual overflow. |
| Count notification | `Source/WebKit/WebProcess/WebPage/WebPage.cpp`, `mainFrameDidLayout`: sends `DidChangePageCount` only when the number changes. `WebPageProxy::didChangePageCount` stores the cached number. No document/layout identity accompanies it. |
| Print separation | `Source/WebCore/rendering/RenderView.cpp`, `shouldUsePrintingLayout`: gated by `document().printing()`. Existing print page geometry cannot be assumed to apply to native screen pagination. PAG3.1 must trace page-style resolution and test it. |

## PAG3.1 screen media and page rules

The support matrix below is verified on the pinned native Linux WPE runtime.
It tests body multicolumn control, native page semantics and native column
semantics, including same-document pagination disable/enable transitions
and a 480 × 640 → 520 × 360 → 480 × 640 viewport change. Both semantics
values are also sent to the unpaginated body-column control. The test checks
new and retained `MediaQueryList` objects, `change` events, actual `@media`
stylesheet effects, fragment rectangles and snapshots at successive logical
pages. It observes reevaluation before making any stylesheet mutation.

| Query | Body columns | Native pages | Native columns |
| --- | --- | --- | --- |
| `(overflow-block: paged)` | False | True | True |
| `(overflow-block: scroll)` | True | False | False |
| `screen` | True | True | True |
| `print` | False | False | False |
| Mode-change reevaluation | Unchanged; correct | Correct, including change events | Correct, including change events |
| Viewport-change reevaluation | Correct | Correct | Correct |

The native API exposes a real publisher-visible media difference from the
control. Switching break semantics does not switch screen/print media.
The existing forced-break fixture establishes the distinction between page
and column breaks; it does not establish full CSS Fragmentation conformance.

| CSS Paged Media feature | Parser/CSSOM | Effect on stock screen layout or paint |
| --- | --- | --- |
| `@page` margins, explicit size, background | Retained | None in either pagination mechanism |
| `@page :first` | Retained | None |
| `@page :left`, `:right` | Retained | None |
| `@page :blank` | Rule discarded | None |
| Named `@page chapter` and element `page: chapter` | Retained | None; the computed `page` query is empty |
| Page counter reset/increment declarations | Retained | No page-counter effect in the snapshots |
| `@top-center` page-margin box | Nested rule discarded; enclosing margin retained | No generated margin content |

For each viewport/mode, adding these page rules leaves the stock fragment
geometry, extent and captured pixels identical to the no-rule control.
The snapshots cover multiple logical page positions, including both page
parities. The counters test also places `counter(page)` and `counter(pages)`
in ordinary generated content; page-rule counter declarations do not change
its rendering. These are screen results, not assertions about print output.
The FW4 binary has not yet run this matrix; target validation remains PAG3.6.

### What printing actually shares

`Style::Resolver::styleForPage` and `PageRuleCollector` are reusable outside
print mode. They resolve styles against the current document's rule sets;
calling them does not require `setPrinting` or print media. The stock screen
fragmentation path does not call them to determine its page boxes.

`Document::pageSizeAndMarginsInPixels` evaluates page descriptors, including
percentage margins, and `PrintContext` consumes page styles and constructs
print page rectangles. `RenderView::shouldUsePrintingLayout` gates print
geometry on document printing state. Native screen pagination instead
constructs a RenderView-owned multicolumn flow. Both paths reach ordinary
block/inline fragmentation and break handling, but they have different page
geometry and painting lifecycles. Activating print rendering to obtain margins
would change publisher media styles and is not an appropriate screen fix.

There are limits in the reusable machinery itself. `PageRuleCollector`
implements first/left/right matching, but its `pageName` returns an empty
string with an unimplemented mapping comment. The `PagePseudoClass` enum
contains first/left/right only. The parser consumes page declarations without
building margin-box child rules. Enabling a screen caller cannot supply these
missing features. Moreover, the collector appends user and author page rules
into `authorDeclarations`; correct user-origin override precedence must not
be assumed without dedicated cascade tests.

### Minimal screen-margin proof

`dependencies/webkit/patches/wpe-screen-page-margins-experiment.patch` changes
only `StyleResolveForDocument.cpp`. When
`KOBALT_WPE_SCREEN_PAGE_MARGINS` is present, with automatic LTR pagination,
it resolves page zero's style, maps nonnegative fixed margins to native
render-root padding, and adds the horizontal margins to the inter-column gap.
The latter preserves the full physical page stride while reducing content
width. It never sets print media, enters `PrintContext` or adds DOM padding.
The patch is separate from the pagination API patch. The optional FW4 configure
switch `KOBALT_WEBKIT_SCREEN_PAGE_MARGINS_EXPERIMENT` includes it in the build
identity; it is off by default and has only been built/tested natively.

With a page rule already present before pagination starts, 17/29/31/43 px
(top/right/bottom/left) produces fragments at X = 43 + n × 480, Y = 17,
with 408 px width and 592 px available height in a 480 × 640 viewport.
A 600 px section fragments as 592 + 8 px. Both native break semantics,
unpaginate/repaginate, and the resize round trip retain the correct margins
and stride. Screen and paged queries remain true; print stays false. The
patched runtime with the environment switch absent exactly matches stock
geometry and snapshots.

This is a feasibility demonstration, not a reliable margin implementation:

- Changing `@page` during pagination leaves render-root padding stale while
  other geometry, including gaps, can change. An additional full-style refresh
  hook was tested and did not repair that behavior; it is excluded from the
  retained patch. Both failed attempts remain in the raw evidence.
- Page zero's style applies uniformly. A `:first` rule would repeat; left/right
  asymmetry and varying per-page sizes require fragment-specific geometry.
  Size descriptors, named pages, counters, backgrounds and margin boxes are
  not implemented by this proof.
- Only fixed nonnegative margins, automatic page length and horizontal LTR
  have been demonstrated. Percentage/auto margins, explicit lengths, RTL,
  vertical writing and appearance-source restoration remain unvalidated.
- The static fixture's DOM extent is 2371 px for five 480 px pages. Final-page
  scroll alignment and the trailing-padding interaction remain work for
  PAG3.2/PAG3.4; the proof does not establish an authoritative native extent.
- The existing reader resets body margins; resolved page margins would be a
  separate publisher input. A user-margin policy needs tested override
  precedence and explicit handling of unsupported publisher page descriptors.

Existing page-style resolution can therefore be reused for screen margins
without print mode. A single root-padding shortcut is insufficient for live
appearance settings or general CSS Paged Media. PAG3.2 compares this
limited native path with viewport-managed margins below; the additional
invalidation/fragment-geometry work prevents preferring it at this point.

### PAG3.1 evidence and reproduction

`platforms/webkit/pagination/media.cpp`, `media-probe.js` and
`media-fixture.xhtml` form the diagnostic. `probe-view.h` shares the original
geometry probe's software-rendering settings. `run-media.sh` runs the matrix;
`verify-media.mjs` verifies query changes, parser output, pixel/geometry parity,
the static-margin proof, and the known dynamic-margin failure.
Raw JSONL and traces live under `build/pag3/pag31/`:

| Directory/file | Evidence |
| --- | --- |
| `stock-pages/` | Unmodified pinned runtime, body and native matrix |
| `margins-disabled/` | One-source patched runtime, switch absent, stock-equivalent output |
| `margins-enabled/` | One-source patched runtime, dynamic stylesheet limitation |
| `margins-static/` | Correct static margins with native mode and viewport transitions |
| `margins-refresh-attempt/` | Unsuccessful extra style-refresh hook, not retained |
| `asan-final.jsonl`, `asan-final.trace` | Final diagnostic under ASan/UBSan; runtime libraries themselves are not instrumented |
| `verification.txt` | Machine-checked matrix result |

Build `wpe-pag3-media` using the existing `build/pag3/native-native` CMake
configuration. The native runtime's release helper prefix is compiled in;
mount the private install there read-only when running these diagnostics:

```sh
podman run --rm --pull=never --network=none --userns=keep-id \
  -v "$PWD:/work:rw" \
  -v "$PWD/build/pag3/runtime/native/install:/dependency-cache/webkit-m0-native-b0ff50682b8215ee178a74943bdaf2648bdd9bd85d646406ee712343fb6b83ec/install:ro" \
  -w /work 662599b1c68c bash -c '
    cmake --build build/pag3/native-native --target wpe-pag3-media &&
    G_DEBUG=fatal-criticals bash platforms/webkit/pagination/run-media.sh stock-pages'
```

On a fresh recovered private native build tree, use
`build-webcore-experiment.sh screen-margins` inside the same tools SDK, mounting the entire
`build/pag3/runtime/native` at its original `/dependency-cache/webkit-m0-native-…`
path read/write and the checkout at `/work`. This applies only the proof patch,
reuses the recovered incremental build and stages a separate library under
`build/pag3/pag31/margins-runtime`. It never modifies published cache entries.
Set `PAG3_MEDIA_PREFIX=/work/build/pag3/pag31/margins-runtime` for the patched
runs. Leave `KOBALT_WPE_SCREEN_PAGE_MARGINS` absent for `margins-disabled`,
and set it to `1` for `margins-enabled`. For `margins-static`, additionally set
`PAG3_MEDIA_STATIC_MARGINS=1` and `PAG3_MEDIA_VARIANTS=c`. Run
`node platforms/webkit/pagination/verify-media.mjs build/pag3/pag31` after all
cohorts complete. Existing output directories are refused.

## PAG3.2 page-margin comparison

Viewport-managed outer margins are the simplest reliable single-page option
in this experiment. They work with body multicolumn, native page semantics and
native column semantics. No further WebCore modification was needed.

| Strategy | Body multicolumn | Native pagination | Assessment |
| --- | --- | --- | --- |
| Smaller WebKit viewport, offset snapshot | Passes live reflow, queries, preview/rollback and alignment | Passes with both break semantics | Preferred single-page candidate |
| Body CSS padding and adjusted column gap | Repeats all margins correctly | Later fragments enter the requested margins | Tied to the body-column implementation |
| CSS padding with `box-decoration-break: clone` | Same result as ordinary padding | Same margin failures as ordinary padding | Accepted CSS does not fix block fragmentation here |
| Experimental page-style margins | Not applicable to body columns | Static proof works; live margin changes remain stale | Not reliable enough to prefer over viewport insets |

The geometry matrix changes independent horizontal/top/bottom margins, swaps
asymmetric margins, changes font size, restores the original geometry, resizes
portrait/landscape, enables a dark paper color, and adds positioned overflow.
It uses the production DOM source, word and range helpers. Source restoration
and requested final-page scroll positions pass for viewport margins, including
the fixture with positioned content. Treating visual overflow as reading pages
remains the known PAG3.0 counting issue for PAG3.4; this margin work does not
resolve it. Trailing padding is retained in every applicable comparison.

### Boundary and compositor prototype

`webkit::Viewport` keeps the reader body size separate from the actual WebKit
content rectangle. The optional final `QMargins` argument to `BookClient::render`
reduces only the renderer viewport. It returns the smaller leased pool image
with its placement in `Page::viewport`. Existing callers use zero margins and
retain their current image dimensions and behavior. Invalid insets are rejected
before changing the candidate viewport.

Links, word hits, selection rectangles and visible selection endpoints are
translated centrally in `BookClient`, after wire geometry is validated.
The confirmed page placement is retained separately from a preview candidate;
query bounds and reply translation use the confirmed/request-specific viewport,
including after a differently sized preview rolls back. Input in an outer
margin returns no word. No resource or frame-pool protocol changed.

`wpe-pag3-margin-host` exercises the real client, resource service, single
WebView, snapshot and leased shared-memory pool. Its headless compositor draws
the borrowed image directly at the content origin without an intermediate
image. It verifies synthetic header/footer strips, page backgrounds, light
and dark paint, links, word/selection/highlight geometry, source reflow,
preview rollback, final-page alignment and the old/new content damage union.
Placement-only changes use that union; changing the paper color requires the
whole body to repaint. Normal and ASan builds pass for all three pagination arms. Zero-margin
rendering and query behavior are checked explicitly.

This is a backend and compositor experiment, not a completed reader settings
feature. The production reader still requests zero margins. Reflows must advance the
existing layout generation so measured chapter totals are invalidated.
Adoption must
carry placement/body dimensions through `ReaderFrame`, reader painting,
damage/refresh regions and thumbnail scaling; existing places that infer the
body size from `frame.image.size()` need to use body geometry instead. This
prototype does not establish physical display refresh behavior or full GUI
integration. RTL/vertical writing remain later correctness work.

### Geometry, appearance and cost

A 480 × 640 body with top/right/bottom/left margins of 17/29/31/43 px uses a
408 × 592 WebKit viewport and paints at body position (43,17). Swapping both
margin pairs while retaining the same content dimensions preserves the raw
snapshot and source identity; only placement changes. Insets are distinct
from the unchanged publisher body-margin normalization.

The smaller snapshot contains 966,144 pixel bytes instead of 1,228,800,
a 21.4% reduction for this example. It adds no rendering image copy. The pool
keeps its original maximum capacity, so this is a reduction in snapshot/copy
work, not a demonstrated reduction in reserved memory. Latency, CPU and PSS
comparisons remain PAG3.5/PAG3.6 work.

Viewport-relative units follow the actual WebKit viewport. The fixture's
`10vw × 10vh` box becomes approximately 40.8 × 59.2 px with viewport insets;
it stays 48 × 64 px with CSS margins in the full viewport. Publisher media
queries may consequently change when user margins change. This behavior is
part of the strategy choice, not a source-position failure.

Native pagination needs its base canvas color synchronized with the CSS/host
paper color. CSS black alone left a white native snapshot canvas and hid white
text. The existing `webkit_web_view_set_background_color` API resolves this,
without a WebCore patch; `PAG3_VIEW_BACKGROUND=1` enables it in the diagnostic.
The themed viewport cohort matches the control's snapshots except for a compact
landscape fragmentation case. That case uses a 418 × 270 content viewport:
source restoration and content bounds pass, but native page semantics produce
different fragment geometry from body columns. Its cause is not established
here and remains a focused PAG3.4 fixture. The verifier records these differences
rather than declaring universal rendering equivalence.

Viewport insets currently describe the outer rectangle of the displayed
viewport. Mirrored placement with equal content dimensions is straightforward,
but independently asymmetric margins on each logical page of a spread require
PAG3.3 page/spread geometry. The single-page result must not be extrapolated to
per-leaf spread margins or used to infer chapter/global page parity.

### PAG3.2 evidence and reproduction

`margins-fixture.xhtml`, `margins-probe.js` and the extended media probe implement
the strategy matrix. `verify-margins.mjs` checks the preferred path and the
observed limitations. `margin-host.cpp` exercises the real Qt client and paints
the captured evidence. The probe can save a focused dark-page PNG using
`PAG3_PROBE_PNG`; the API-background captures demonstrate the canvas fix.

Raw records, normal/sanitizer client logs, light/dark/highlight PNGs, source
checks and the scoped Qt 5 syntax result are under `build/pag3/pag32/`.
The existing renderer geometry/transport and PAG3.1 results are reused;
the expanded probe's default behavior is also checked against PAG3.1.
WebKit and Qt runtime libraries are not sanitizer-instrumented; the host/client
integration and pool ownership use the repository's sanitizer preset.

From this checkout, prepare the existing desktop target and stage the prepared
Qt SDK runtime into this worktree. No Qt build or SDK installation is performed:

```sh
KOBALT_DEPENDENCY_CACHE=/home/sherman/kobo-dev/kobalt/build/dependency-cache \
  bash platforms/webkit/pagination/prepare-margin-host.sh
bash platforms/webkit/pagination/run-margin-host.sh
# Repeat preparation with PAG3_HOST_PRESET=linux-sanitize, then:
PAG3_HOST_BUILD=desktop-linux-sanitize PAG3_HOST_TAG=asan \
  bash platforms/webkit/pagination/run-margin-host.sh
```

Inside the WPE tools image, with the same private runtime/helper-prefix mounts
as PAG3.1, build `wpe-pag3-media` and run `run-margins.sh`. Defaults compare
`viewport css clone` with body (`a`) and native (`c`) variants. Repeat viewport
with `PAG3_VIEW_BACKGROUND=1`, `PAG3_MARGIN_STRATEGIES=viewport` and
`PAG3_MARGIN_LABEL_SUFFIX=-themed`. The page-style comparison sets
`PAG3_MARGIN_STRATEGIES=page`, `PAG3_MARGIN_VARIANTS=c`,
`PAG3_MARGIN_PREFIX=/work/build/pag3/pag31/margins-runtime`,
`KOBALT_WPE_SCREEN_PAGE_MARGINS=1` and `PAG3_VIEW_BACKGROUND=1`.
Existing matrix outputs are refused. Verify saved results with
`node platforms/webkit/pagination/verify-margins.mjs build/pag3/pag32`.

## PAG3.3 multiple-page spreads

Native pagination can show two logical leaves in a single snapshot, but it
does not supply spread navigation or reliable layout transitions automatically.
The experimental probe compares the existing body control with native page
and column semantics in the same software-rendered, single-WebView setup.
It does not add a permanent renderer, change the frame transport, or expose
unfinished spread settings in the reader GUI.

For viewport width `W`, interleaf gap `G`, and two leaves, the prototype uses
integer `L = floor((W - G) / 2)`. A logical leaf advances by `L + G`; a spread
advances by `2 * (L + G)`, including the gap after its second leaf. Thus an
800-pixel viewport with a 24-pixel gap uses 388-pixel leaves, a 412-pixel leaf
stride and an 824-pixel spread stride. Scrolling by the viewport width would
drift. Both implementations need these same calculations. Automatic native
page length (`0`) uses the full viewport dimension; it does not choose two
leaves in landscape. The caller must choose one or two leaves and supply an
explicit length for two. Portrait/landscape transitions exercise that policy.

The fixed fixture supplies an odd number of full-height logical leaves;
a second fixture supplies natural flowing text. The probe changes gaps,
viewport dimensions and one/two-leaf layouts in the same document, walks every
estimated spread forward and backward, resolves the previous source anchor
after reflow, and queries links, words and selection endpoints on both leaves.
A source range spanning the leaves supplies annotation/highlight rectangles.
The verifier checks backward/forward content identity, scroll alignment,
source restoration and live geometry. These geometry checks do not establish
that an estimated page count is correct; fixed-fixture leaf coverage and
expected occupancy are checked separately where layout is reliable. DOM range
rectangles include element boxes as well as text; flowing-content counts are
estimates pending PAG3.4's fragment/overflow investigation. A spread without a
link is not necessarily empty: flowing paragraphs span multiple leaves.

| Case | Finding |
| --- | --- |
| Horizontal body columns | Explicit lengths and gaps work; one/two-leaf transitions retain sources and complete leaf coverage. |
| Horizontal native pages/columns | Both leaves render and live geometry works, but changing page length/gap can leave previous layout geometry in use. Both break semantics exhibit this. |
| Final odd spread | Both need additional scroll extent to align its first leaf and leave the unused final leaf blank. |
| RTL | Whole spreads use negative horizontal offsets; native single/two-leaf transitions also exhibit stale geometry. |
| `vertical-rl` | Fixed-leaf native horizontal progression works. The body control needs a physical column axis and a page-width body; its inherited inline-axis columns otherwise run vertically. |
| `vertical-lr` | Fragment placement is irregular in both native and the adjusted body control. Scroll alignment and successful queries alone do not establish correct leaves. |
| Chapter starts | Each chapter starts at local spread zero. The reload cohort replaces the document in the same WebView and verifies its shorter, incomplete final spread independently. |

For example, the body fixture has nine leaves at both 800-pixel and 400-pixel
lengths. After the native transition to 400, the first geometry observation
still has a 7200-pixel extent. Interpreting those old coordinates with the new
stride estimates seventeen leaves and permits blank navigation targets.
Later transitions can undercount instead. The native cached count remains
nine in this example, but provides neither the current fragment positions nor
a layout generation proving which geometry it describes. It cannot safely
replace the bridge's layout validation. Exact examples and both successful
and failing cohorts are retained rather than forcing agreement.

Extra animation frames and a completed snapshot before the geometry query
do not repair this transition. A diagnostic that detaches and reattaches the
body's children does: horizontal native page/column outputs then match the
body control's geometry and snapshot hashes throughout the fixed-fixture
transitions. This is evidence of a layout invalidation problem, not a proposed
application-side SDK workaround. Rebuilding publisher renderers would add
ownership, latency and state risks. PAG3.4 below supplies a targeted WebCore
fragment-invalidation proof instead. No such workaround was added to BookClient
or the retained reader.

The source supports this investigation: `Page::setPagination` requests style
recalculation; `RenderView::computeColumnCountAndWidth` reads the page length
during layout. The document pagination style explicitly carries the gap and
column progression, whereas length is read separately. This identifies an
invalidation path to investigate; it is not yet a proved root cause or a
justification for a speculative WebCore patch.

Uniform outer viewport insets still surround the entire spread. They cannot
express independent inner/outer margins for each leaf. Stock screen `@page`
styles remain ineffective, and the PAG3.1 margin proof deliberately supports
only uniform automatic LTR pages. Extending it to asymmetric spread leaves
would require new per-fragment geometry; neither `:left`/`:right` rules nor
mirrored margins were established by that proof. No further page-style patch
was justified in this milestone.

Native pagination therefore does not yet demonstrate reliable spreads with
less implementation complexity. It removes the body's column declarations,
but retains logical-page versus spread mapping, signed strides, final-extent
padding, chapter alignment, source restoration and geometry queries, and adds
an unresolved transition issue. The minimal body comparison needs just its
column width/gap overrides, plus a physical-axis adjustment for vertical
writing. General vertical correctness and authoritative fragment/count APIs
remain PAG3.4 work; performance and device measurements remain PAG3.5/PAG3.6.

### PAG3.3 evidence and reproduction

Build `wpe-pag3-spreads` in `build/pag3/native-native` using the existing WPE
tools SDK and private runtime. Run `platforms/webkit/pagination/run-spreads.sh`
inside that SDK with the private install mounted at its original compiled
helper prefix, as in PAG3.1. The runner refuses an existing result directory.
It writes JSON, diagnostic traces and representative two-leaf PNGs under
`build/pag3/pag33/<label>/`.

- `matrix`: unchanged native behavior and the body control, fixed and flowing
  fixtures, LTR/RTL and both vertical writing modes.
- `initial-spread`: fresh two-leaf body/native geometry and pixel parity,
  without renderer reconstruction, followed by a real chapter reload.
- `reattach-ltr`: diagnostic renderer reconstruction; fixed-fixture body/native
  geometry and pixel parity. `PAG3_SPREAD_REATTACH=1` selects this diagnostic.
- `vertical-axis-final`: `PAG3_SPREAD_BODY_AXIS=1` adjusts only the body control;
  `PAG3_SPREAD_RELOAD=1` loads the next chapter through WebKit in the same view.
- `initial-ltr`, `settled-ltr`, `snapshot-barrier`, `vertical-axis` and
  `diagnostics/`: exploratory controls. `vertical-axis` also applied the CSS
  override to native bodies and is excluded from the equivalent comparison.
- `asan.jsonl`, `asan.trace`, `asan.png`: ASan/UBSan and fatal-GLib run of
  snapshot ownership, source queries, transitions and a real chapter reload.

`PAG3_SPREAD_DIRECTIONS` and `PAG3_SPREAD_FIXTURES` narrow the runner.
`PAG3_SPREAD_START` starts at a selected configuration for an isolated initial
layout. Run `node platforms/webkit/pagination/verify-spreads.mjs
build/pag3/pag33` after the cohorts complete. Verification preserves known
pagination failures as explicit findings rather than accepting them as
successful fixed-leaf layouts. Snapshot drawing was inspected for horizontal
and vertical spreads. The probe builds with warnings as errors; source checks, formatting and shell
syntax pass. Existing PAG3.2 real-client and Qt 5 checks remain applicable
because this milestone changes only the standalone investigation target.
No full application rebuild, visible GUI or physical Forma testing was needed.

## PAG3.4 pagination correctness

A small WebCore patch repairs the stale native spread geometry. It does not
make native page counts authoritative or remove the need to align incomplete
spreads. The expanded fixtures retain body columns as the control, and compare
unmodified native behavior with the patched library under both break semantics.

### Fragment invalidation

`Page::setPagination` invalidates styles, but page length is consumed directly
by `RenderView::computeColumnCountAndWidth`. Merely dirtying the RenderView's
layout and intrinsic widths does not repair the failure. Invalidating its
`RenderMultiColumnFlow` fragment map as well does: the map's invalidation flag
sets `pageLogicalSizeChanged` during layout, which forces descendant layout
through the fragment-width checking path. The two experiments isolate the
missing fragment invalidation from a generic timing or repaint problem.

`wpe-pagination-invalidation-experiment.patch` adds that invalidation after an
actual pagination-setting change. Unchanged settings still return immediately.
It does not detach publisher nodes, enter print mode, change DOM content, or
add work to scrolling with unchanged settings. The complete spread matrix
repeats fixed and flowing fixtures, both semantics, direction changes, gaps,
viewport changes, source restoration and chapter reloads. Fixed LTR, RTL and
`vertical-rl` leaves retain their expected coverage without blank targets.
`vertical-lr` placement remains a separate limitation shared with body columns.

The FW4 recipe enables the patch only with
`KOBALT_WEBKIT_PAGINATION_INVALIDATION_EXPERIMENT=ON`; its contents participate
in dependency-cache identity. The native proof was built against the recovered
2.54.2 sources. ARM compile/link and device cost are still later-milestone
validation. `rendering_version` advances for this layout change; parser formats
and saved reading data do not change. The patch is an experimental candidate,
not a production adoption decision or a measured performance optimization.

### Correctness differences

| Fixture | Observed behavior at the initial common viewport |
| --- | --- |
| `break-before` / `break-after: page`, legacy `page-break-before` / `page-break-after: always` | Native page semantics force a new page. Body and native column semantics ignore these page-specific breaks. |
| `break-before` / `break-after: column` | Body and native column semantics force a new leaf; native page semantics ignore the column-specific break. |
| `break-inside: avoid`, legacy `page-break-inside: avoid` | All avoid splitting the tested group. The legacy inside property maps to general avoidance, unlike explicit `avoid-page`. |
| `break-inside: avoid-page` | Native page semantics move the tested group; column semantics permit its split. Text geometry and native fragment count can consequently differ. |
| Forced left/right breaks | Native page semantics place the left and right markers on successive correctly alternating leaves; column semantics do not. |
| Widows/orphans | Both compute the requested values as three. The widow fixture splits its seven lines four/three as requested; the orphan fixture splits two/five despite requesting three orphans. This limit is shared by both mechanisms. |
| Nested columns | Readable nested-column overflow extends horizontally beyond the outer fragment; native outer `pageCount` stays one while DOM text occupies further reading positions. The diagnostic source-to-spread restoration also fails in some nested reflows in both mechanisms. |
| Large image, inline SVG, table | The real synthetic publication image decodes, replaced content follows the common reader limits, and the fixtures paginate under both mechanisms. Native column initial geometry and snapshot pixels match the body control; later table reflows show unresolved geometry/paint differences. |
| Fixed content | The fixed marker stays at its viewport position while turning pages. |
| Partial final page | The short final leaf is real content; it must not be discarded merely because its text occupies only a small part of the leaf. |
| Screen `@page` rules | The stock size, margin and alternating-margin declarations remain ineffective; the PAG3.1 support limits still apply. |

The other horizontal column-semantics fixtures match body geometry and snapshot
pixels through the tested reflows. The table exception is retained explicitly;
the fragment invalidation proof does not establish universal reflow parity.

Typography changes use a user-style variable so the requested font size is
verified from computed style. Source restoration, images, margins, live hit
testing, appearance preview, rollback and snapshot composition also run through
the existing real BookClient host with the patched library, including its
sanitizer build. The extended direction cohort records the precise nested and
vertical failures instead of treating a completed render as general support.

### Counts, overflow and final alignment

The positioned-only fixture has normal text on one leaf and a 2637-pixel DOM
scroll extent at an 800-pixel viewport. Native count one is correct for its
normal fragmented content; dividing the scroll extent invents four pages.
The mixed fixture has three genuine text leaves and the same positioned
extent. Native count three again describes those fragments correctly. These
results qualify the earlier PAG3.0 count disagreement: visual overflow is not
by itself evidence of a faulty native count.

The opposite problem occurs with nested columns: their text is readable
outside the first outer fragment, so using native count one would lose content
that the current DOM navigation can reach. Text-only counting is not a general
replacement either: nontext content, blank block fragments, forced blanks,
positioned reading content and nested overflow require an explicit policy.
No replacement count algorithm was installed in the reader.

`RenderMultiColumnSet::addOverflowFromInFlowChildren` adds the final logical
column rectangle to layout overflow. Ordinary partial final leaves therefore
have sufficient scroll extent in the tested single-page layouts. Two-leaf
spreads are different: the final logical rectangle ends at the real last leaf,
without a missing partner leaf. With three 400-pixel leaves in an 800-pixel
viewport, scrolling clamps to 400 instead of the required final-spread origin
800. The application knows the spread grouping; the pagination API does not.
The probe's trailing extent aligns that incomplete spread. Removing it globally
would regress valid spread navigation, while padding to visual-overflow-derived
counts can create blank reading targets. No speculative scroll-extent patch
was retained.

The count notification comes from `WebPage::mainFrameDidLayout` only when its
numeric value changes. It carries no document or layout generation. The thin
cached GLib getter therefore cannot identify the layout behind its value.
`RenderView::pageCount` reads only the first outer multicolumn set. Although
`RenderMultiColumnSet::columnRectAt` could support a richer asynchronous geometry
API, it would need document/layout identity, all relevant fragment sets and a
policy for readable overflow. Exposing one rectangle list alone would not make
reading counts authoritative. The bridge retains its DOM navigation and source
queries until those requirements are demonstrated.

### PAG3.4 evidence and reproduction

`correctness-probe.js` reuses `wpe-pag3-spreads` rather than adding another
WebView harness. `run-correctness.sh <label>` writes JSON, traces and snapshots
to `build/pag3/pag34/<label>`. The synthetic image is served through the
admitted publication URI scheme, with a successful decode checked explicitly.
Run it inside the same prepared SDK and helper-prefix mounts as PAG3.3.

- `stock` / `fixed`: matched correctness fixtures before/after the patch.
  The patched run sets `PAG3_CORRECTNESS_PREFIX` to the staged `fragments-runtime`.
- `spreads-fixed`: the complete PAG3.3 spread matrix with the patched library,
  using `PAG3_SPREAD_PREFIX`, `PAG3_SPREAD_OUTPUT`, physical body-axis control
  and actual chapter reloads. `spreads-invalidation` and `spreads-fragments`
  preserve the unsuccessful root-only experiment and the focused successful fix.
  The long exploratory root-only runner ended with a shell parse error after
  being edited while active; it is excluded from final verification. The
  completed `initial-fix` cohort independently records the root-only failure.
- `directions-fixed`: focused RTL and vertical correctness cases, preserving
  unresolved nested/vertical geometry and source failures.
- `widows-computed`: computed widow/orphan values and actual line distribution,
  separating cascade support from the observed orphan limit.
- `probe-asan.*` and `build/pag3/pag32/pag34-{fix,asan}-*`: standalone probe and
  real-client sanitizer/preview/rollback evidence. External WebKit/Qt libraries
  remain uninstrumented and leak detection is disabled.
- `alignment-probe-*`, `alignment-probe.js`, `initial-fix`: exploratory results,
  excluded from the final verification. The initial alignment probe incorrectly
  requested a single leaf inside a spread; the final probe navigates whole spreads.

`build-webcore-experiment.sh pagination-invalidation` applies and stages the
private proof using the existing build runner. It refuses a source tree carrying
the other WebCore experiment, keeping the margin and invalidation cohorts
independent. Published dependency-cache entries remain read-only. Run
`node platforms/webkit/pagination/verify-correctness.mjs build/pag3/pag34` to
check the completed cohorts. Source checks, formatting, shell syntax and the
native warnings-as-errors build accompany this verification. Application
Qt 5 checks are reused because no shared application C++ changed. Physical
Forma testing and performance measurements have not started in this milestone.

## PAG3.5 performance investigation

The principal measured native retained-turn increment comes from
`RenderView::paint` filling the pagination background before painting the
normal root background. It occurs in both the intermediate surface paint and
the snapshot paint. A targeted zero-gap experiment removes this extra work
while preserving the tested pixels, source positions and freshness barriers.
It is an experimental candidate pending physical/device validation.

### Attribution

The recovered WP2 tracer is extended with media-query, page-style,
pagination-setting and native-background scopes. The optimized native and
ARM entries retain the same API and PAG3.4 invalidation fix. Every comparison
uses matched fixtures, resources, fonts, software settings, snapshot API and
frame pool. Recording-off controls accompany coarse tracing; they calibrate
recording cost, not the cost of compiled-in instrumentation. Detail mode
supplies call counts and elapsed aggregates, not production timing.

Long-text Cortex-A9 coarse scope CPU medians, in milliseconds:

| Scope | Body control | Native page semantics |
| --- | ---: | ---: |
| Full layout on first-traversal crossing | 138.31 | 143.60 |
| Style resolution on crossing | 13.51 | 13.16 |
| Media-query evaluation on crossing | 0.045 | 0.048 |
| Intermediate paint on retained turn | 5.62 | 13.95 |
| Snapshot paint on retained turn | 11.81 | 20.36 |

These are separate inclusive scopes, not additive phase budgets. Retained
turns execute zero layouts, style resolutions, media-query evaluations,
page-style resolutions and actual pagination-setting changes. Both mechanisms
perform one intermediate paint and one snapshot paint. Stock screen
pagination never calls the page-style resolver in these workloads; its
unsupported `@page` features do not explain the measured overhead. The proxy
already suppresses unchanged pagination properties.

Detailed layout batches on long-text crossings have identical width, shaping
and inline work counts across mechanisms: 15,372 width calls, 12 HarfBuzz calls, 1,540 inline
and line-pagination calls, and no widow restart. Native column semantics show
the same pattern. The remaining cold-layout increment is small relative to
the measured paint increment; no speculative layout optimization was added.

The Kobalt source scan remains substantial under emulation, but shared by both
mechanisms: median source marks are about 63 ms for body columns and 61 ms for
native pages on the retained-turn cohort. These are quantized bridge wall
marks, not thread CPU. They cause no layout on these turns. Preview rollback
reuses its source data and performs no source scans. A richer page-count API
would still lack the source anchors and overflow policy identified in PAG3.4;
no DOM scan was removed on the strength of an unvalidated native count.

### Zero-gap background experiment

`wpe-zero-gap-background-experiment.patch` gates the native background fill on
the actual fragment-set gap when `KOBALT_WPE_SKIP_ZERO_GAP_FILL` is present.
A missing fragment set conservatively retains the fill. Gapped spreads retain
the original behavior, including gaps introduced by page-style geometry.
The proof uses the reader's opaque paper backgrounds; transparent roots and
other compositing configurations remain unverified. It introduces no surface,
copy, retained-paint cache or snapshot reuse, and preserves both frame barriers.

The FW4 recipe includes it only with
`KOBALT_WEBKIT_ZERO_GAP_BACKGROUND_EXPERIMENT=ON`, with a distinct content key.
The runtime flag is also opt-in. The profiling patch contains the same guarded
experiment plus CPU scopes; use the standalone patch for an uninstrumented
candidate. This is a paint-only experiment, with no pagination/parser or saved
format change beyond PAG3.4's cache-policy update.

Matched long-text native-page measurements, fill enabled versus suppressed:

| Measurement | Fill | Suppressed |
| --- | ---: | ---: |
| Native Linux background CPU per turn, median | 1.326 ms | 0.007 ms |
| Native Linux turn wall, median / p95 | 23.71 / 35.58 ms | 23.63 / 28.28 ms |
| Cortex-A9 background CPU per turn, median | 16.654 ms | 0.032 ms |
| Cortex-A9 turn wall, median / p95 | 116.40 / 143.84 ms | 102.06 / 158.77 ms |
| Cortex-A9 session child CPU, median | 6816 ms | 6249 ms |

The turn samples span three fresh sessions. The direct CPU scope accounts for
most of the earlier extra native paint CPU. Native x86 wall latency shows no
meaningful median gain. Emulated turn median improves about 12%, while p95
worsens in this sample; a tail-latency gain is not established. Native column
semantics also preserve output and reduce the background cost.

Emulated forward-crossing medians move from 372.3 to 337.2 ms, but the unchanged
body control also moves from 349.6 to 323.1 ms. That wall-time reduction is
confounded by run variability; it should not all be attributed to the patch.
The native session CPU reduction is about 8.3%, against about 1.5% variation in
the body control. Physical measurements remain necessary.

The normalized synthetic preview cohort uses three fresh sessions per arm.
Native-page previews perform two intermediate paints and one snapshot paint,
with zero layouts and reused rollback source data. Their emulated background
CPU falls from 24.88 to 0.05 ms and render median from 127.5 to 102.4 ms.
Font reflow executes two full layouts under both mechanisms in this fixture;
it is not a native-only extra-layout finding. These small cohorts screen
behavior and attribution rather than establish release latency distributions.

### PAG3.5 evidence and reproduction

The recovered profiling bundle is owned by this worktree under
`build/pag3/pag35/recovered/`; its archive SHA-256 is
`685d4925cfecca8c25c91c5bbe5f5f34ba71734092bdb7103b691ae9f63bb59c`.
Prepared native and ARM sources/builds are copied locally. No runtime assets
are read from the old worktree and no published SDK/cache entry is modified.
Apply the API, invalidation and profiling patches in that order to a prepared
2.54.2 entry. Reverse the original WP2 trace patch first if reusing its
instrumented ARM entry. Preserve the compiled prefixes and prepared toolchain
mounts described in the recovered WP2 BUILD.txt.

`build-webcore-experiment.sh pagination-profile` builds the native proof;
`zero-gap-background` selects the standalone paint patch from an unprofiled
private tree. `PAG3_WEBKIT_OUTPUT` selects a fresh staging destination so frozen
runtime evidence is preserved. The profile and standalone paint patches are
alternative build treatments, not patches to apply together.

Run `cmake -DARCH=native -DLABEL=<fresh-label> -P
platforms/webkit/pagination/profile.cmake` from the repository root, or select
`ARCH=arm`. It holds the shared evaluation lock, waits for registered builds,
and uses inherited `taskset` affinity (`KOBALT_PERF_CPUS`, default `0-3`);
this host lacks the container cpuset controller. All builds finish before
measured runs. The renderer diagnostics use a drained FIFO; WebProcess coarse
records use the recovered fixed-size mmap buffer without per-event file writes.
Empty/saturated buffers and corrupted source records are negative controls.

- `matrix-{native,arm}`: recording-off/coarse body, page and column treatments.
- `paint-{native,arm}`: identical candidate binaries, alternating `fill`/`skip`
  with `PAG3_PROFILE_MODES="fill skip"`. Native prefix is selected through
  `PAG3_PROFILE_NATIVE_PREFIX`; ARM through `PAG3_ARM_BUNDLE`.
- `detail-{native,arm}`: long flowing text and images, selected with
  `PAG3_PROFILE_MODES=detail` and one trial. Detailed timing is excluded from
  coarse timing claims.
- `preview-flow-{native,arm}`: `PAG3_PROFILE_SCENARIO=preview`; the existing probe
  omits authored column breaks only when `KOBALT_WPE_PROBE_FLOW` is set.
  The earlier `preview-native`/`preview-arm` authored-break runs and `smoke-*`
  are diagnostic controls.
- `pag34/pag35-skip`, final-paint comparisons, themed margin captures and
  `pag32/pag35-skip*` real-client/sanitizer runs verify publisher content, source
  geometry, incomplete final spreads, dark paper, previews and rollback.

`summarize-profiling.mjs` and `summarize-preview.mjs` join renderer requests to
WebProcess scopes and preserve operation/session data and median/p95 tables.
`verify-profiling.mjs` checks complete planned cohorts, cross-build frame/source
identity and phase invariants. `verify-paint-experiment.mjs` checks the paint
and geometry controls. Raw logs, mmap files, build/source hashes and validation
results remain under `build/pag3/pag35/`. Neither Forma nor VirtualNickel was
used in this milestone; gapped-spread performance and physical input-to-paint
validation remain PAG3.6 work.

## PAG3.6 performance and device validation

### Matched inputs and timing boundaries

PAG3.6 removes the phase-profiling patch from the private SDK builds and
applies the standalone zero-gap background experiment. The GLib pagination
API and PAG3.4 fragment invalidation remain common to all treatments.
No phase buffer, tracer scope or dormant profiling hook is used. The body
control, native pages, native columns and optimized native pages load the
same SDK on each platform. Only optimized pages set
`KOBALT_WPE_SKIP_ZERO_GAP_FILL=1`. The static page-style proof is excluded from this performance matrix: it
leaves render-root padding stale during live margin changes and only
demonstrates automatic LTR page-zero geometry. Its static success and
remaining limits are recorded in PAG3.1/PAG3.2.

| Input | Single-page start | Two-page start |
| --- | --- | --- |
| Software content viewport | 1440 × 1920 px | 1920 × 1440 px |
| Page geometry | One leaf, zero gap | Two 948 px leaves, 24 px gap |
| Text | 24 px, then 30 px reflow | Same |
| Content-margin reflow | Remove 120 px width and 160 px height | Same |
| Orientation transition | Landscape, two leaves | Portrait, one leaf |
| Restore | Original orientation and 24 px text | Same |
| Fonts | Bundled Noto Serif regular, bold, italic and bold italic | Same |

`KOBALT_WPE_SPREAD_PAGES=auto` enables the experimental retained-renderer
geometry; `2` forces two leaves. `KOBALT_WPE_SPREAD_GAP` defaults to 24 px.
The wire column counts displayed spreads. Single-page defaults remain
unchanged when these flags are absent. Body and native treatments retain
the same resource service, source algorithms, two snapshot barriers and
frame pool. The zero-gap optimization deliberately does not remove the
background fill from the 24 px gapped spread. These measurements use equal
integer leaf lengths; fractional leaf geometry was not evaluated.

The synthetic flowing-text fixture accompanies the checksum-pinned
Gutenberg Alice and Moby Dick EPUBs in `tests/fixtures/screenshot-books.json`.
`export-epub.mjs` exports four admitted spine items and their publisher
resources for the existing flat resource transport. It changes local URLs
only and records the original EPUB checksum and per-resource before/after
hashes. It does not measure ZIP opening or whole-book import. The original
EPUBs and exports live in this worktree; no runtime reads another checkout.

Each fresh renderer traverses the four items twice. It enters the first
column on the forward traversal and the final column on the second,
with adjacent turns and returns at every stop. An adjacent preview includes
its rollback before the response. Font reflow, a smaller content viewport,
orientation and restoration follow. This measures the PAG3.2 content-viewport
margin strategy, without claiming completed appearance controls or a
comparison against unsupported page-box margins.

First-frame and crossing times are request-to-frame round trips through the
resource service and shared-frame publication. They exclude the EPUB host
opening and Qt presentation. Preview timing includes rollback; ordinary
turn timing excludes the external fingerprint calculation. The probe's
parent samples renderer-tree PSS and memory headroom out of band, reports
the active reading checkpoint and checks that every helper exits. CPU is
child-process CPU across the session, excluding the external controller.
Medians and empirical nearest-rank p95 are reported separately by fixture,
layout and environment. A p95 over three opening samples is their maximum.

Initial Linux cohorts used the container's serif fallback and are retained
as diagnostics in `matrix-native-single` and `matrix-native-spread`.
They are excluded from the matched cross-platform comparison. The matched
Linux run explicitly selects the same Noto font files as ARM. The initial
canaries and transfer failures are retained separately from final data.


### Single-page retained turns

Values are median / p95 milliseconds.

| Environment | Publication | Body | Native pages | Native columns | Optimized pages |
| --- | --- | ---: | ---: | ---: | ---: |
| Linux | long-flow | 23.4 / 25.0 | 23.7 / 35.7 | 23.7 / 30.7 | 23.6 / 24.9 |
| Linux | alice | 23.5 / 34.9 | 23.5 / 31.3 | 24.1 / 33.2 | 23.9 / 30.8 |
| Linux | moby-dick | 25.3 / 35.0 | 27.2 / 35.3 | 29.2 / 35.6 | 27.3 / 34.8 |
| CortexA9 | long-flow | 102.9 / 148.2 | 116.2 / 171.7 | 116.3 / 167.4 | 101.4 / 142.5 |
| CortexA9 | alice | 50.3 / 70.5 | 69.8 / 113.0 | 67.6 / 94.0 | 55.4 / 98.5 |
| CortexA9 | moby-dick | 90.5 / 185.0 | 113.0 / 199.5 | 106.0 / 203.9 | 97.1 / 185.2 |
| FW4 | long-flow | 113.8 / 172.0 | 127.6 / 182.4 | 128.7 / 182.9 | 111.7 / 168.7 |
| FW4 | alice | 54.7 / 76.6 | 73.3 / 123.0 | 71.2 / 95.5 | 57.0 / 105.2 |
| FW4 | moby-dick | 96.4 / 198.2 | 122.5 / 220.9 | 115.3 / 214.3 | 110.3 / 206.2 |
| Forma | long-flow | 497.8 / 661.4 | 593.6 / 763.4 | 594.4 / 755.5 | 485.6 / 669.2 |
| Forma | alice | 234.8 / 315.0 | 364.6 / 499.7 | 363.7 / 467.3 | 237.2 / 368.7 |
| Forma | moby-dick | 416.9 / 705.2 | 558.8 / 797.2 | 556.1 / 849.9 | 427.2 / 663.4 |

### Two-page retained turns

Values are median / p95 milliseconds.

| Environment | Publication | Body | Native pages | Native columns | Optimized pages |
| --- | --- | ---: | ---: | ---: | ---: |
| Linux | long-flow | 22.8 / 34.7 | 23.6 / 35.5 | 23.5 / 35.6 | 23.7 / 36.7 |
| Linux | alice | 24.9 / 34.7 | 25.5 / 31.7 | 25.5 / 33.5 | 25.9 / 31.6 |
| Linux | moby-dick | 29.7 / 36.8 | 29.5 / 36.8 | 31.0 / 37.9 | 29.8 / 36.7 |
| CortexA9 | long-flow | 104.1 / 158.0 | 124.4 / 170.6 | 122.2 / 179.4 | 122.7 / 176.4 |
| CortexA9 | alice | 53.9 / 69.1 | 76.4 / 95.1 | 69.1 / 92.0 | 76.2 / 95.0 |
| CortexA9 | moby-dick | 98.6 / 210.3 | 121.0 / 229.4 | 119.7 / 233.5 | 120.7 / 239.7 |
| FW4 | long-flow | 113.8 / 171.7 | 134.1 / 192.7 | 136.3 / 189.1 | 133.8 / 192.1 |
| FW4 | alice | 55.7 / 72.6 | 81.3 / 103.7 | 74.8 / 125.1 | 81.7 / 111.2 |
| FW4 | moby-dick | 105.3 / 219.6 | 128.5 / 255.9 | 131.6 / 252.9 | 131.9 / 255.2 |
| Forma | long-flow | 500.3 / 661.8 | 631.5 / 809.6 | 626.8 / 804.4 | 634.2 / 797.1 |
| Forma | alice | 247.1 / 359.7 | 425.2 / 516.5 | 406.2 / 502.1 | 416.3 / 516.6 |
| Forma | moby-dick | 438.2 / 721.9 | 615.9 / 842.7 | 597.1 / 909.8 | 620.4 / 842.9 |

The flowing-text fixture isolates pagination overhead without publisher forced breaks. Real-book rows retain their authored rules, so page semantics can change source coverage. Optimized pages match unoptimized pages exactly in pixels and source metadata. All repeated trials are deterministic. Matched frame pixels and full source metadata agree across all four environments, for both long walks and isolated transitions.

### Physical cold frames and previews

Flowing-text protocol workload; median / p95 milliseconds. First-frame excludes host EPUB opening. Preview includes rollback. The separate rollback column is its DOM-bridge interval, not another snapshot.

| Start | Configuration | First frame | First traversal crossing | Return traversal crossing | Preview and rollback | Rollback bridge |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| single | Body | 2097.7 / 2137.2 | 1683.4 / 1786.9 | 1758.3 / 1795.8 | 679.2 / 683.2 | 29.0 / 29.1 |
| single | Native pages | 2211.1 / 2381.2 | 1694.7 / 1797.1 | 1828.8 / 1839.1 | 840.2 / 852.2 | 104.9 / 106.2 |
| single | Native columns | 2192.8 / 2391.6 | 1687.4 / 1772.7 | 1835.1 / 1906.6 | 841.1 / 894.6 | 104.7 / 106.7 |
| single | Optimized pages | 2000.7 / 2159.0 | 1593.2 / 1657.8 | 1655.8 / 1787.5 | 667.0 / 678.4 | 28.3 / 29.6 |
| spread | Body | 2776.1 / 2778.2 | 2377.3 / 2480.8 | 2449.4 / 2459.8 | 711.7 / 720.8 | 40.3 / 40.9 |
| spread | Native pages | 2294.7 / 2323.3 | 1786.7 / 1884.3 | 1957.5 / 2003.1 | 917.6 / 938.5 | 121.3 / 128.5 |
| spread | Native columns | 2289.8 / 2297.2 | 1785.3 / 1885.0 | 1947.9 / 1988.1 | 927.5 / 928.8 | 129.3 / 129.5 |
| spread | Optimized pages | 2289.1 / 2292.3 | 1780.8 / 1906.8 | 1952.5 / 1981.2 | 936.6 / 938.3 | 129.4 / 130.7 |

### Isolated reflows and layout switches

The short flowing-text pass starts at the first page. It restores the original content dimensions after measuring margins, then keeps 30 px text through both orientation changes. Thus the switch measurements contain neither a font-size change nor a margin reset. The original long walk retains its combined margin-reset/orientation and orientation/font-restoration samples under explicitly combined metric names. Those samples are not used as pure switch costs.

Values are median / p95 milliseconds on the Forma. The switch follows the orientation: portrait single to landscape spread, or the reverse for the spread start.

| Start | Configuration | Font 24 to 30 px | Apply content margins | Restore content margins | Switch orientation/layout | Switch back |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| single | Body | 1701.8 / 1705.4 | 2065.6 / 2070.3 | 1997.6 / 2018.0 | 2452.6 / 2477.9 | 2019.3 / 2047.5 |
| single | Native pages | 1810.2 / 1834.6 | 1256.3 / 1290.5 | 1309.7 / 1333.7 | 3298.5 / 3356.5 | 2471.6 / 2481.1 |
| single | Native columns | 1831.7 / 1833.4 | 1269.3 / 1280.5 | 1346.3 / 1356.6 | 3279.5 / 3347.6 | 2472.6 / 2480.4 |
| single | Optimized pages | 1694.1 / 1712.6 | 1156.5 / 1164.7 | 1205.9 / 1226.6 | 3251.2 / 3258.2 | 2326.7 / 2342.9 |
| spread | Body | 1936.3 / 1950.8 | 2468.9 / 2491.3 | 2249.0 / 2269.7 | 2132.3 / 2137.3 | 2352.3 / 2385.0 |
| spread | Native pages | 2731.4 / 2740.6 | 2397.2 / 2474.4 | 3258.9 / 3264.3 | 2457.5 / 2531.0 | 3267.7 / 3268.4 |
| spread | Native columns | 2738.8 / 2772.7 | 2400.2 / 2427.3 | 3258.2 / 3266.7 | 2455.1 / 2523.9 | 3306.4 / 3335.3 |
| spread | Optimized pages | 2725.6 / 2738.5 | 2396.7 / 2421.9 | 3241.1 / 3251.9 | 2342.9 / 2361.3 | 3240.2 / 3256.4 |

The equivalent isolated runs also pass on Linux, Cortex-A9 and FW4. Their complete timings, including font restoration, are in the isolated cohort TSV files. Viewport-margin reflow and gapped spreads remain distinct operations; the zero-gap optimization is inactive while the spread has a 24 px gap.

### CPU and memory on the Forma

Flowing-text long-walk workload. CPU is the median renderer-tree session total. Peak is the largest sampled PSS across trials; active PSS is the median reading checkpoint. RAM headroom is the lowest global available-memory sample. It includes the rest of the system and controller, while renderer-tree PSS excludes Nickel and the controller. These are separate observations, not peaks to add together.

| Start | Configuration | Session CPU ms | Peak PSS MiB | Active PSS MiB | Lowest RAM headroom MiB |
| --- | --- | ---: | ---: | ---: | ---: |
| single | Body | 25700 | 114.2 | 103.1 | 252.0 |
| single | Native pages | 27790 | 115.2 | 103.5 | 251.2 |
| single | Native columns | 27870 | 114.6 | 103.3 | 251.8 |
| single | Optimized pages | 24950 | 114.0 | 103.1 | 252.3 |
| spread | Body | 30470 | 114.9 | 103.5 | 251.3 |
| spread | Native pages | 29990 | 114.7 | 103.8 | 251.4 |
| spread | Native columns | 30050 | 114.0 | 103.2 | 251.4 |
| spread | Optimized pages | 29880 | 114.3 | 103.3 | 251.3 |

Across the real-publication runs, sampled renderer-tree peaks reach 132.9 MiB. Pagination does not provide a consistent memory reduction. Emulator PSS includes translation memory; its available-memory field describes the host, so it is not a Forma resource budget. Both FW4 containers report zero cgroup OOM events and are removed after evidence collection.

### Live reader input to paint

The installed Qt 5.2.1 reader (`60bc244d`) remains in the same Nickel process. Only its renderer launcher is temporarily bound to the owned SDK payload. A uniquely identified EPUB packages the same four Alice chapter resources, with new package/title/navigation metadata. The portrait reader window stays 1440 × 1920 with its normal header/footer reservation and 46 px source text. The spread flag forces two leaves in that same window; these portrait measurements are separate from the landscape protocol cohorts. No global appearance preference is changed.

`webkit.pagination.turns` in `platforms/eval/scenarios.json` supplies the forward/back steps. The Forma adapter waits for accepted input, the matching paint start, paint completion and display-flush completion; opening and closing wait for reader and menu events. Each configuration has fresh renderer profiles and a warm Nickel process. The opening column measures the complete reader-shown interval, including host preparation and presentation, without claiming a cold OS cache.

Values are median / p95 milliseconds. Paint has 60 accepted physical-key samples per configuration, equally split between forward and backward turns. Opening has three samples, so its p95 is the observed maximum.

| Layout | Configuration | Reader opening | Input to software paint | Input to flush completion | Paint / body ratio |
| --- | --- | ---: | ---: | ---: | ---: |
| single | Body | 4941.5 / 4952.2 | 234.3 / 291.9 | 234.0 / 292.0 | 1.000 |
| single | Native pages | 5160.5 / 5267.1 | 337.7 / 366.8 | 337.5 / 367.0 | 1.441 |
| single | Native columns | 5070.8 / 5074.2 | 340.1 / 375.1 | 339.5 / 375.0 | 1.451 |
| single | Optimized pages | 4961.4 / 4970.8 | 244.0 / 273.9 | 244.0 / 274.0 | 1.041 |
| spread | Body | 5028.4 / 5051.2 | 246.0 / 274.6 | 246.0 / 275.0 | 1.000 |
| spread | Native pages | 5231.2 / 5234.7 | 373.3 / 450.0 | 373.5 / 450.0 | 1.517 |
| spread | Native columns | 5139.8 / 5286.3 | 375.0 / 441.8 | 375.0 / 442.0 | 1.524 |
| spread | Optimized pages | 5210.2 / 5287.8 | 368.0 / 387.2 | 368.0 / 387.0 | 1.496 |

Single-page native pages add about 44% to the body median. Skipping the redundant zero-gap fills reduces that median from 337.7 to 244.0 ms, compared with 234.3 ms for body columns; its p95 is 273.9 ms versus 291.9 ms for body. Gapped native spreads remain about 50% slower in this reader workload because the guard retains their background fill. These are accepted Qt key-to-paint/flush intervals on hardware, not optical panel-waveform completion. The source key timestamp has a different clock offset and is not subtracted from diagnostic monotonic timestamps.

Alice has forced page breaks on both `div.chapter` and `h2`. Native page semantics leave a blank leading left leaf in the spread; body and native column semantics are evaluated separately. This is a source-coverage difference, not an optimized-paint change. Reading-paper pixels are deterministic across live trials, and optimized pages exactly match native pages after excluding the changing clock/header/footer. See the retained captures for [body spread](../../build/pag3/pag36/live-1-control-spread/page.png), [native page spread](../../build/pag3/pag36/live-1-pages-spread/page.png) and [native column spread](../../build/pag3/pag36/live-1-columns-spread/page.png).

### Evidence and device restoration

Raw long-walk cohorts are `matrix-native-noto-{single,spread}`, `matrix-arm-{single,spread}`, `matrix-fw4` and `matrix-forma` under `build/pag3/pag36`. The `isolated-*` cohorts hold the short transition pass. `live-<trial>-<variant>-<layout>` holds accepted input/paint/flush records and captures; `forma-live/live/` preserves the stopped renderer traces and complete case diagnostics. Per-cohort JSON/TSV summaries retain absolute medians, nearest-rank p95, sample sizes and ratios. `benchmark-binaries-sha256.txt`, font hashes, fixture provenance and build logs identify the inputs. The SDK libraries contain the zero-gap flag and no phase-profiler environment strings. First-party request tracing is enabled consistently in all treatments.

Initial font-mismatched Linux data, canaries, FAT extraction/FIFO setup failures and the first flush-matching timeout are excluded from the reported cohorts and retained as diagnostic evidence. A separate analyzer check rejects corrupted source data, wrong requested positions, profiling artifacts and incomplete runs. Final C++ builds, WPE transport/source tests, normal and sanitized real-client margin checks, shared-scenario checks and repository source guards pass. The final assertion-only probe changes do not alter the admitted benchmark operations; frozen renderer binaries are used by the added transition runs.

The sealed local archive is `build/pag3/evidence/PAG3.6-69809669.tar.gz`, with a sibling SHA-256 file and an internal file manifest. A second verified copy is retained under `/home/sherman/kobo-dev/kobalt/build/webkit-pag3-evidence/`. It contains raw results, excluded attempts, frozen inputs, source snapshots and restoration evidence. Device-library captures and diagnostics remain private in this permission-restricted archive. Full application and release suites were not repeated; the affected WPE builds, real-client checks and shared-scenario tests supply this milestone’s targeted validation.

The initial separate hidden staging directory was not excluded by this device’s library settings. Its owned text/image assets were removed from the library through a normal full rescan after relocation under the already-excluded Kobalt cache. The test EPUB and temporary menu action are removed after collection. Postflight verifies the original launcher checksum, the original Nickel PID, no active reader or renderer descendants, and removal of owned payloads and temporary profiles. The installed reader and existing book files are preserved. The normal full rescan refreshed Home’s library count from 371 to 358. Pre-existing excluded runtime notices, including the build-options and FreeType files seen in the original Home preview, remain on disk; no existing book file was deleted by the test scripts.

### PAG3.6 reproduction

Use `profile.cmake` for the shared evaluation lock and CPU affinity. Build only
the retained renderers and footprint probe with the existing CMake configuration;
use the untraced API/invalidation/zero-gap SDK libraries and helpers. Freeze
those renderer binaries before changing diagnostics. The native fontconfig file
must point to the same four bundled Noto Serif files used by ARM. Leave phase
profiling variables absent and pagination tracing off; request tracing stays on.

For a fresh long-walk cohort, from the repository root:

```sh
PAG3_PROFILE_STAGE=pag36 \
PAG3_PROFILE_NATIVE_PREFIX=/work/build/pag3/pag36/native-runtime \
PAG3_ARM_BUNDLE=/work/build/pag3/runtime/arm-pag36-bundle \
PAG3_RENDERER_ROOT=/work/build/pag3/pag36/renderers \
FONTCONFIG_FILE=/work/build/pag3/pag36/fonts-native.conf \
PAG3_PROFILE_FIXTURE_ROOT=/work/build/pag3/pag36/fixtures \
PAG3_PROFILE_FIXTURES="long-flow alice moby-dick" \
PAG3_PROFILE_TRIALS=3 PAG3_PROFILE_MODES=off \
KOBALT_WPE_PROBE_LAYOUT_SEQUENCE=1 KOBALT_WPE_SPREAD_PAGES=auto \
KOBALT_WPE_PROBE_LANDSCAPE=0 \
cmake -DARCH=native -DLABEL=fresh-native-single \
  -P platforms/webkit/pagination/profile.cmake
```

Repeat with `ARCH=arm` for Cortex-A9. Landscape starts set
`KOBALT_WPE_PROBE_LANDSCAPE=1`, with a fresh label. The isolated pass additionally
sets `KOBALT_WPE_PROBE_TRANSITIONS=1` and selects `long-flow` only. Summarize each
completed cohort with `node platforms/webkit/pagination/summarize-performance.mjs
<directory>`; add `--transitions` for the short pass. Existing results are refused.
`export-epub.mjs EPUB FRESH_DIRECTORY ZIP_PATH0 ZIP_PATH1 ZIP_PATH2 ZIP_PATH3`
exports the four admitted XHTML resources and records their provenance.

`run-performance.sh` runs the same ARM payload directly on FW4 hardware.
The payload supplies `bundle/bin/`, matching `bundle/libexec/` launchers,
`bundle/lib/`, `fonts/`, `fonts.conf`, and exported `fixtures/`. On FAT, use
regular files for the library SONAME; profiles and FIFOs belong on tmpfs.
Put owned payloads under an already-excluded Kobalt cache directory and verify
the device's exclusion first. Hidden paths alone are insufficient.
`PAG3_PERFORMANCE_FIXTURES`, `PAG3_PERFORMANCE_LAYOUTS`,
`PAG3_PERFORMANCE_VARIANTS` and `PAG3_PERFORMANCE_TRIALS` narrow a run.
The isolated binary can be selected with `PAG3_PERFORMANCE_PROBE=probe-isolated`.

For an owned running FW4 container, `profile.cmake` also accepts `ARCH=target`,
`CONTAINER=<owned-container>` and `STAGE=<absolute-onboard-payload-path>`.
It uses that payload's container-side owner, preserves the shared lock and
runs the same target script with CPU affinity. The emulated payload launchers
use QEMU plus the copied stock FW4 loader for WPE; Nickel keeps its normal
runtime. The FW4 lane used the Sage profile at the matching firmware and
1440 × 1920 size, software display, four-CPU quota and 1024 MiB container limit.
Its newer QEMU reports generic process names, so role-name counters are zero;
the process-group sampler still includes the full three-process renderer tree.

`forma.mjs` uses an already authenticated SSH control socket. It never records
credentials. `tap` takes raw panel coordinates, `key` admits Forma page keys
193/194, and `capture` copies the framebuffer before compression. The
[KOReader Forma definition](https://github.com/koreader/koreader/blob/master/frontend/device/kobo/device.lua)
selects the snow touch protocol; its
[input handler](https://github.com/koreader/koreader/blob/master/frontend/device/input.lua)
uses the contact key for release. This Forma accepts 32-bit evdev packets on
`event1`; its portrait logical `(x,y)` maps to raw `(y,1439-x)`. Contacts last
90 ms and all subsequent GUI steps wait on completion conditions.

`forma-live.sh` owns only temporary launcher selection and case lifecycle.
It refuses an active reader, saves the original launcher checksum, binds an
owned script, and prepares a fresh tmpfs profile/FIFO for each case. The
`forma.mjs ... trial OUT LABEL VARIANT LAYOUT STAGE` adapter targets the uniquely
named owned EPUB, verifies its active URI, runs the shared JSON scenario,
captures the resulting page, closes through the visible reader controls,
and collects stopped-process evidence. It is scoped to this Forma and installed
reader, not a generic device runner. Restore the launcher before cleanup/rescan.
Run `summarize-live.mjs build/pag3/pag36` to verify all completed live trials.

## Reproduction

Use the cached WPE tools SDK image `662599b1c68c` with no network pulls.
`platforms/webkit/pagination/prepare-baseline.sh` takes the evidence archive,
patched native install, patched ARM install, ARM bundle, stock FW4 loader
root, and output directory `build/pag3`. It copies the inputs, preserves
the archive, records hashes and adjusts only the copied QEMU launchers.
Existing outputs are refused. Build scripts relocate only the private
pkg-config files; published dependency-cache entries remain read-only.

From the experimental checkout:

```sh
podman run --rm --pull=never --network=none --userns=keep-id \
  -v "$PWD:/work:rw" \
  -v /home/sherman/kobo-dev/kobalt/build/dependency-cache:/dependency-cache:ro \
  -v /usr/bin/qemu-arm:/opt/pag3-qemu:ro \
  -e PAG3_QEMU=/opt/pag3-qemu \
  -e "PAG3_FIXTURES=short-flow long-flow images-flow" -w /work 662599b1c68c bash -c '
    bash platforms/webkit/pagination/build-baseline.sh native &&
    bash platforms/webkit/pagination/build-baseline.sh arm &&
    bash platforms/webkit/pagination/run-baseline.sh correctness native &&
    bash platforms/webkit/pagination/run-baseline.sh geometry native &&
    bash platforms/webkit/pagination/run-baseline.sh performance native &&
    bash platforms/webkit/pagination/run-baseline.sh correctness arm &&
    bash platforms/webkit/pagination/run-baseline.sh performance arm'
```

Run measurements serially with other benchmark activity stopped.
The runner holds a per-experiment lock, closes its descriptor in child
processes, and uses fresh ephemeral cache/runtime directories per session.
`PAG3_FIXTURES` can select another space-separated performance workload list.
Use a new results directory or preserve the old one before rerunning.

Inside the SDK, summarize each architecture with:

```sh
build/pag3/native-native/wpe-pag3-summary build/pag3/results/performance-native
build/pag3/native-native/wpe-pag3-summary build/pag3/results/performance-arm
```

The initial ARM harness failure is preserved in
`build/pag3/results/arm-harness-failure/`; the copied launchers referred to
the old QEMU environment variable. The earlier native run without a FIFO
is preserved in `performance-native-without-phase-trace/` and excluded
from the instrumented comparison.

## Validation

Native and ARM control and API renderers compile against the recovered
runtime libraries. Renderer peer/IPC and source-location CTest checks pass.
The existing retained-view fixture passes delayed-resource, source-restore,
preview, rollback and live-hit-testing checks. The geometry probe verifies
the forced-page and final-alignment distinctions described above.

The final flowing-content run exits successfully. The result reader verifies
complete matched sessions and output parity. Each performance trace contains
a successful render record for every requested frame. The negative-control
runner requires the specific scroll-alignment failure, rather than accepting
an arbitrary nonzero exit. Shell syntax, new C++ formatting and
`git diff --check` pass. A reverse dry-run verifies the recovered runtime
source contains the unchanged API patch.

Build logs, `regression-ctest.log`, `regression-retained.log`, input hashes,
source diff and the raw result manifest are under `build/pag3/`. Full Qt
application tests, fresh WebKit recompilation, physical display latency,
VirtualNickel and device runs were not part of this milestone.

## Review boundary

PAG3.0 established comparable controls. PAG3.1 verified screen media behavior
and separated parsed page rules from working screen support. PAG3.2 identifies
viewport-managed outer margins as the simplest reliable single-page candidate
and supplies a real-client/compositor prototype. These findings do not choose
the final pagination architecture or complete appearance GUI integration.
PAG3.3 demonstrated spread geometry. PAG3.4 repairs native fragment invalidation
and distinguishes fragment counts from readable overflow, while retaining the
remaining correctness limits. PAG3.5 identifies the redundant zero-gap background
fill and supplies a measured paint-only candidate. PAG3.6 verifies the cost
on Linux, Cortex-A9, FW4 and the Forma, with separate live-reader and isolated
transition measurements. The zero-gap candidate preserves output and reduces
single-page paint cost; gapped spreads retain the fill. Existing correctness
and page-style limits remain.
PAG3.7 recommends native page semantics with the targeted fixes, viewport-managed
outer margins and a deliberately limited screen CSS contract. The assessment
identifies production acceptance gaps and the required adoption work. PAG3 is
approved and committed; [PAG4](WPE-PAG4.md) owns implementation and its review
boundaries before production integration.
