# PAG3 native WebKit pagination investigation

## Scope and status

PAG3.0 uses rebased `feature/webkit-snapshot-engine` commit `649a2d1b`
in experimental branch `feature/webkit-pag3`. PAG3.0 was approved and
committed as `e4523b13`. PAG3.1 changes remain unstaged for review.
PAG3.2 through PAG3.7 await subsequent milestone reviews. The user has
already authorized physical Forma testing; no device deployment has
been needed for this baseline milestone.

The control retains body multicolumn pagination. The opt-in
`KOBALT_WPE_NATIVE_PAGINATION_EXPERIMENT` build uses viewport pagination
with either page-break or column-break semantics. Both keep the single
WebView, DOM source navigation, resource service, snapshots and shared
frame pool. This is an investigation, not a production adoption decision.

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
PAG3.4 must distinguish overflow from actual fragmented content.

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
appearance settings or general CSS Paged Media. PAG3.2 should compare this
limited native path with viewport-managed margins and assess the needed
invalidation/fragment-geometry work before preferring it.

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
`build-screen-margins.sh` inside the same tools SDK, mounting the entire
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

PAG3.0 established comparable controls and reproduced the earlier findings.
PAG3.1 verifies screen media behavior, separates parsed page rules from actual
support, and demonstrates static screen margins with a deliberately limited
patch. Neither milestone decides which pagination architecture to adopt.
PAG3.2 must evaluate reliable user-margin strategies, including the native
invalidation limitation. Spreads, extended correctness, profiling, VirtualNickel,
physical Forma comparisons and the architectural recommendation remain later
milestones. Stop for review before starting PAG3.2.
