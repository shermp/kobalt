# WPE WebKit internal profiling

The production reference is `e418916e34d569d76e373736767cd93431124275`.
It uses one WebView, body columns with final-column padding, the guarded
DOM-M5 appearance and source scans, all-image readiness and the two-frame
snapshot barrier. WPE WebKit 2.54.2 is pinned by the release archive SHA-256
`f3284e19e47fcb5ac8c63c2e1c113dbd65b2423eb8a545f5b345707829004f56`
and the patches in `dependencies/webkit/patches/`.

The dominant measured long-text cost on the Forma was one full
fragmented layout pass per first-traversal spine crossing. The Kobalt
DOM bridge was the next large measured wall interval. Retained turns
ran zero layouts and performed two paints. The first follow-up is
to check for redundant source-position queries within the bridge.

## Baseline

The guarded DOM-M5 long-text standalone run on Forma firmware 4.38.23852
took 1,631 ms median and 1,682 ms p95 for forward crossings. Same-spine
turns were 331 ms median and 374 ms p95. The readiness study measured
1,077 ms median and 1,197 ms p95 between the final scheme response and
`LOAD_FINISHED` on crossings that served only XHTML. Scheme completion is
measured in the renderer process. WebCore can still be consuming the
response after that boundary. [Forma baseline](WPE-DOM-M5.md#standalone-forma-results) ·
[Readiness study](WPE-DOM-M4.md#navigation-readiness)

Fresh WP0 controls used the existing footprint probe at 1,440 × 1,920
and 24 px. Three fresh sessions per workload supplied 18 forward
crossings and 48 same-spine turns. Times are median / nearest-rank p95
in milliseconds.

| Workload | Native crossing | Native turn | Cortex-A9 crossing | Cortex-A9 turn |
| --- | ---: | ---: | ---: | ---: |
| Short | 41.3 / 43.4 | 23.3 / 24.4 | 83.9 / 167.8 | 35.4 / 47.1 |
| Long | 57.6 / 64.0 | 23.5 / 35.6 | 327.5 / 413.7 | 85.1 / 101.1 |
| Embedded fonts | 41.0 / 44.4 | 23.5 / 25.3 | 100.1 / 240.5 | 42.9 / 54.3 |
| Images | 49.1 / 89.7 | 23.5 / 26.5 | 150.2 / 322.9 | 38.1 / 53.2 |
| RTL and Unicode | 41.0 / 43.9 | 23.5 / 25.3 | 115.8 / 217.1 | 42.5 / 54.8 |
| Links | 42.0 / 43.7 | 22.9 / 25.7 | 116.9 / 227.4 | 63.2 / 76.3 |
| Publisher CSS | 41.0 / 45.6 | 23.4 / 26.5 | 162.7 / 321.3 | 42.7 / 62.6 |

Long backward crossings into the final column were 57.4 / 66.5 ms
native and 336.8 / 377.9 ms in emulation, with nine samples per platform.
Long initial open after handshake was 114.7 / 114.9 ms native and
1,606.4 / 1,663.5 ms emulated. The existing long font reflow from 24 to
30 px took 49.3 / 50.4 ms native and 315.4 / 320.2 ms emulated. The latter
two cohorts have three observations each. Largest sampled renderer-tree
PSS was 168.5 MiB native and 295.9 MiB emulated on the long fixture. QEMU
memory and CPU include translation.

The native lane uses the archived WPE-M0 Release `-O1 -DNDEBUG` build
with JIT enabled. The FW4 runtime uses headless Skia, Release
`-O2 -DNDEBUG`, the C-loop, and disables JIT and WebAssembly. Native,
emulator and archived hardware numbers are separate cohorts.

## Sampling

Native Linux perf recorded `cpu-clock:u` at 799 Hz with an 8 KiB user
stack, a monotonic clock and inherited sampling. On the known call stack,
DWARF recovered the full expected chain with and without a frame
pointer. Frame-pointer sampling missed the caller chain in the
omit-frame-pointer binary and resolved substantially fewer WebProcess
ancestors on the real workload. Use DWARF for the native release build.

For 84 native long forward crossings, the WebProcess used an estimated
34.05 ms of sampled user CPU per crossing. About 17.36 ms per crossing
fell between final scheme response and load finish. The largest
identified path passes through document completion, frame layout and
`RenderMultiColumnFlow::layout()`. The following are inclusive sample
shares within that post-response window. A sample can match multiple paths.

| Path | CPU clock | Cycles |
| --- | ---: | ---: |
| Layout | 32.4% | 30.4% |
| Multicolumn layout | 31.6% | 31.1% |
| Render-tree updates | 13.7% | 13.2% |
| CSS and style resolution | 7.1% | 5.5% |
| XHTML parsing and DOM | 5.0% | 5.6% |
| Fonts and text measurement | 2.2% | 1.8% |
| No matched subsystem label | 25.3% | 33.1% |

The cross-process navigation path also carries parsing, allocation and
dispatch frames. Parser completion can call layout. Count actual input
parsing separately from document close. The main WebProcess thread
accounted for most samples, while the JIT, heap and receive workers were
active. NetworkProcess samples occurred on initial opening and were
below sampling resolution on the measured forward crossings and turns.

For 224 long same-spine turns, graphics paths matched 39% of WebProcess
user CPU samples during the DOM bridge and 85% during the snapshot
interval. Native stacks identify both
`NonCompositedFrameRenderer::updateRendering()` and
`WebPage::paintSnapshotAtSize()`. The bridge also carries range geometry
and JavaScriptCore work. Samples do not establish whether the two paint
paths duplicate work. On images, decode paths matched 63% of sampled
WebProcess CPU during the forward DOM bridge, with PNG decoding visible.
Font and RTL controls had a larger font and text share than plain text.

The Forma kernel (`4.1.15-00287-gc98fdced63d6`) accepted software CPU-clock
sampling and returned ARM registers and user-stack data. Hardware
cycles returned `ENOENT`, and kernel call-chain mode failed to recover
a known Thumb caller chain. The firmware disables Ftrace and scheduler
statistics. Procfs maps, stat, status, smaps and wchan can be read.
Use elapsed and thread CPU phase markers where sampling cannot resolve
work or waiting. Validate host-side ARM unwinding before relying on
its call paths.

## Phase measurements

The opt-in WebProcess trace counts actual render-root layout passes and
records monotonic wall and thread CPU times. It correlates WebKit
events with the renderer's existing scheme, load, bridge and snapshot
events. Inline and font detail is aggregated per layout pass.

On the long-text fixture, each forward crossing executed one full
layout and one multicolumn flow. Median layout thread CPU was 9.31 ms
native and 158.02 ms under Cortex-A9 emulation. The surrounding
post-response wall interval was 18.86 ms native and 228.28 ms emulated.
Style resolution, render-tree commit and parsing also contributed.
No balancing relayout or widow restart occurred in this workload.
The flow scope includes block and inline layout, so it cannot isolate
the incremental cost of fragmentation. Detailed tracing counted
15,372 inline width measurements and 12 HarfBuzz calls per crossing.

Long same-spine turns executed no layout passes. Each had one actual
noncomposited surface paint and one snapshot paint. The two native
median thread CPU intervals were 3.15 ms and 8.35 ms. The equivalent
emulated intervals were 5.92 ms and 12.69 ms. Rendering updates also
included work outside the surface paint.

The experimental patch applied directly to the pinned WebKit archive
and built with the unchanged release flags on both architectures.
Matched controls preserved pixel fingerprints and serialized page
metadata on all seven workloads. Coarse tracing kept forward timing
medians within 2.4 ms of control on both architectures in this sample.
Detailed tracing had a higher emulated forward p95. Use coarse mode
for timing and detail mode for text call counts. The matched physical
comparison is below.

## Controlled diagnostics

The navigation diagnostic stops at `LOAD_FINISHED` before ReaderSession
pagination-tail work or snapshot capture. It serves identical long XHTML
and resources with the same 1440 × 1920 viewport and font settings.
Each navigation variant ran in three fresh sessions on both runtimes.

| Forward navigation | Navigation wall median / p95 | Full-frame layout CPU median / p95 |
|---|---:|---:|
| Native, body columns | 21.10 / 22.96 ms | 10.19 / 10.81 ms |
| Native, continuous | 17.27 / 18.86 ms | 6.68 / 7.10 ms |
| Cortex-A9 emulation, body columns | 245.57 / 319.35 ms | 175.66 / 255.25 ms |
| Cortex-A9 emulation, continuous | 197.56 / 270.74 ms | 126.83 / 190.63 ms |

The median reduction across matched forward pairs was 3.38 ms layout
CPU natively and 25.14 ms under emulation. Both modes ran one full
layout pass. The detailed runs counted 15,372 width measurements and
12 HarfBuzz calls per crossing in both modes. The treatment therefore
isolates incremental work within fragmented layout on this fixture.

The synthetic widow fixture forced 16 restarts under the authored
3/2 rule. Setting 1/1 removed those restarts and reduced the inline
layout count from 48 to 32, with little change in layout CPU. The
2/2 treatment retained the restarts natively and removed them under
emulation. All variants produced 32 columns. The representative
long-text workload had no widow restarts.

Simplifying selector matching reduced style CPU from 8.50 to 3.19 ms
natively and from 65.98 to 26.19 ms under emulation on the same synthetic
DOM. Removing inline wrappers with the simpler stylesheet reduced
layout CPU and held the column extent fixed. Both column count and
layout CPU grew as text length increased, so the length sweep alone
cannot separate those two effects. Embedded font files were fetched on
initial open and reused during equivalent navigation in the retained
process. The embedded-font case still performed more shaping on every
load. Fresh profiles did not reset the operating system page cache.

After settling, a real column scroll produced one intermediate paint
and zero layouts. A no-op scroll produced neither. Font-size and
viewport changes each produced one layout and one paint. Holding an
embedded font response shifted paint timing on both runtimes while
the total paint count stayed fixed. Holding a PNG response increased
the native paint count from three to five and left the emulated
median at three. No production rendering or readiness behavior
changed. Physical Forma validation is a separate measurement.

## Physical Forma findings

On FW 4.38.23852, stock long text took **1,898 ms** median to deliver
a first-traversal spine crossing and **622 ms** for a same-spine turn.
A cold crossing loads a spine document in the retained WebProcess.
Initial opening starts a fresh process. The OS page cache stayed enabled.

| Standalone operation | n per arm | Stock median / p95 | Coarse median / p95 |
| --- | ---: | ---: | ---: |
| Long-text initial open | 3 | 2,360 / 2,417 ms | 2,418 / 3,518 ms |
| Long-text first-traversal crossing | 9 | 1,898 / 1,932 ms | 1,869 / 1,931 ms |
| Long-text revisit at the last column | 9 | 1,987 / 2,258 ms | 2,001 / 2,214 ms |
| Long-text same-spine turn | 48 | 622 / 949 ms | 629 / 936 ms |
| Image-heavy first-traversal crossing | 9 | 1,119 / 1,148 ms | 1,099 / 1,208 ms |
| Embedded-font first-traversal crossing | 9 | 597 / 661 ms | 584 / 674 ms |

All 24 standalone sessions completed. Across 576 checked frames, the
matched variants produced identical fingerprints, column counts and
serialized page and source records. Standalone used 1,440 × 1,920 with
24 px text. Against stock, paired coarse forward differences were
+0.19 ms median and +16.32 ms p95. Detailed tracing added 190.78 ms
to the paired median. Coarse paired same-spine differences were
+1.45 ms median and +168.14 ms p95. The three coarse opens, including
a 3.52 s observation, leave open overhead unresolved. For n=3 and n=9
the empirical p95 is the sample maximum.

### Cold-spine phase breakdown

These are Forma medians for nine initial long-text forward crossings
in three fresh coarse sessions. CPU is WebProcess thread CPU. Font
detail comes from the same nine positions in separate detailed runs.
A dash denotes an unmeasured value.

| Phase | Wall (ms) | CPU (ms) | Calls or passes | Scope |
| --- | ---: | ---: | --- | --- |
| Resource delivery | 12.37 | — | 1 response, 28 chunks | Kobalt scheme service for 110,945 bytes. WebProcess data callbacks took 149.95 ms wall and 86.36 ms CPU across 14 calls, including XHTML input. |
| XHTML parsing and DOM | 57.19 | 48.08 | 14 | XHTML input. Document completion encloses downstream layout. |
| CSS parsing | 0.63 | 0.65 | 2 | WebProcess stylesheet parse. |
| Style resolution | 81.01 | 57.62 | 4 | WebProcess style scopes across the full request. |
| Render-tree updates | 82.58 | 63.64 | 2 | WebProcess commit scopes across the full request. |
| Font selection, shaping and width | 0.08 selection, 0.64 HarfBuzz, 104.42 width | — | 39 selection, 12 HarfBuzz, 15,372 widths | Elapsed detail aggregates inside layout. They can overlap each other and the inclusive inline aggregate of 428.36 ms. |
| Layout and fragmentation | 991.41 | 553.05 | 1 full pass | Nested multicolumn flow used 987.56 ms wall and 551.02 ms CPU, including ordinary block and inline layout. Zero balancing relayouts and widow restarts. |
| Intermediate paint | 27.49 | 23.23 | 1 | Surface paint across the full request. |
| Image processing | 0 | 0 | 0 | In the separate image-heavy workload, forward requests used 250.49 ms median decode CPU and 45.24 ms layout CPU. |
| IPC and scheduling | 0.76 finish handoff, 0.19 reply queue to send | — | 1 each | Observed WebProcess-to-UI load finish and Kobalt wire boundaries. Runnable, blocked and other IPC time are unresolved. |
| Kobalt DOM bridge | 406.80 | — | 1 | Includes a 182 ms median trailing source-position scan and the rendering freshness barriers. |
| Snapshot | 82.40 | 51.39 | 1 | UI acquisition wall and nested WebProcess snapshot CPU. Snapshot paint alone was 70.81 ms wall and 51.21 ms CPU. |
| Shared-memory copy | 36.64 | — | 1 | Kobalt copy after snapshot acquisition. |

Navigation to UI LOAD_FINISHED took 1,338.95 ms median, including
1,316.35 ms after the final scheme response. SchemeComplete took
1,160.92 ms wall and 672.05 ms CPU, inclusive of document completion
and layout. The union of hooked wall intervals left 5.45 ms median
and 27.71 ms p95 uncovered after the final response. Scope wall time
can contain off-CPU time. The residual cannot quantify waiting or
scheduling. Summing the rows would double count nested work and
combine independent medians.

Retained long-text turns ran zero layout passes. Their intermediate
and snapshot paints used 22.56 and 51.28 ms median thread CPU. The
analogous coarse first-traversal request-to-frame medians were
54.64 ms native, 365.72 ms emulated and 1,869.15 ms physical. Frame
layout CPU medians were 9.38, 157.35 and 553.05 ms. Native uses a
different optimized configuration. Emulation substantially
understated this Forma's absolute latency.

### Live ReaderSession under Nickel

The installed 60bc244d plugin drove both matched runtimes through the
same disposable EPUB with 46 px text. Six sessions supplied 48 accepted
unbuffered turns. Starting and ending spine, column and text size
matched across arms.

| Stock live operation | n | Input to ReaderSession frame median / p95 | Input to Qt paint median / p95 |
| --- | ---: | ---: | ---: |
| Same spine | 18 | 321 / 460 ms | 382 / 564 ms |
| Forward revisit | 3 | 1,643 / 2,597 ms | 1,733 / 2,686 ms |
| Backward revisit | 3 | 1,742 / 2,692 ms | 1,835 / 2,767 ms |

Renderer finish to ReaderSession frame preparation was under 1 ms
median in each cohort. Stock frame-to-painted medians were 64 ms
on same-spine turns and 90 ms on forward revisits. Driver submission
was about 0.8 ms median. Physical panel completion was unmeasured.
Coarse live traces recorded one full pass on each boundary revisit,
with 626 ms forward and 643 ms backward median layout CPU. The
same-spine turns ran no layout and performed both paints. Live
session variation left tracing overhead inconclusive. The
supplementary offscreen probe timed out and was excluded.

Long stock sessions used a median 113 MiB peak renderer-tree PSS and
205 MiB sampled peak combined with Nickel. The lowest available
memory across 24 sessions was 192 MiB. Standalone frequency
observations reached 996 MHz. Nickel contributed additional CPU in
four sessions. The standalone kernel log showed no new OOM or fatal
renderer failure. The binary phase buffer was 512 KiB per traced
WebProcess. Postflight verified the original launcher and Nickel PID
and removal of the test EPUB, temporary runtime and helpers.

### Sampled call paths

The evidence bundle includes native flame graphs for cold open,
forward navigation, retained turns, images, fonts, RTL and publisher
CSS. The largest named long-text post-response path ran through scheme
completion, XMLDocumentParser::end, Document::implicitClose,
LocalFrameViewLayoutContext::performLayout, RenderView::layout and
RenderMultiColumnFlow::layout. Inline item building and line layout
were prominent below that path.

Retained turns exposed paths through
NonCompositedFrameRenderer::updateRendering and
WebPage::paintSnapshotAtSize, with Skia glyph operations in both.
PNG decoding appeared through ImageLoader::decode, PNGImageDecoder
and png_process_data. Native sampling identifies paths and physical
traces measure phase counts and times. Forma caller-chain
reconstruction remains unvalidated.

## Ranked optimization candidates

Scope timings are budgets for investigation. Each follow-up needs a
measured reduction and equivalent rendering and navigation.

| Rank | Candidate and category | Evidence and next experiment | Difficulty and correctness risk | Memory, maintenance and Kobalt suitability |
| --- | --- | --- | --- | --- |
| 1 | Remove redundant trailing source-position queries within a frame. **Kobalt only**. | Trailing scan was 182 ms inside the 407 ms bridge. Count repeated geometry across existing guarded batches, then test sharing only within the same document, appearance and layout generation. | Medium effort and risk. Compare exact anchors, final columns, empty and image-only positions, RTL, links and annotations. | Bound memory to one request. No WebKit patch. Good Kobalt candidate if the overlap and frame savings are measured. |
| 2 | Remove duplicate image decode requests with the existing readiness guarantee. **Kobalt only**. | Image-heavy cold requests used 250 ms decode CPU. Distinguish first decodes from repeats per resource and generation before changing dispatch. | Medium effort and high risk around animated and late images, failures, cancellation and page completeness. | Prefer sharing in-flight work. Track image PSS. No WebKit patch. Good Kobalt candidate if duplicate work is verified. |
| 3 | Remove repeated calculations inside the inline and fragmented layout pass. **Targeted WebKit patch**. | Forma used 553 ms layout CPU. Body-column versus continuous diagnostics isolated paired reductions of 3.38 ms native and 25.14 ms emulated with identical width and shaping counts. Identify the repeated operations first. A physical incremental fragmentation estimate is unavailable. | High effort and risk to line breaks, widows, columns, RTL and publisher styling. | Keep any reuse local to the pass. Medium patch maintenance. Suitable for Kobalt as a small independently reviewable patch with physical gains. |
| 4 | Test sharing work between intermediate and snapshot paint. **Targeted WebKit patch**. | Real scroll triggers one paint without layout. Forma same-spine intermediate paint used 22.56 ms CPU. Measure damage, frame and readiness equivalence at the two paint entry points. | High effort and risk to frame freshness, previews and late resources. Preserve both readiness barriers. | Additional retained surfaces would raise memory. Medium to high patch maintenance. Conditional Kobalt candidate after lifecycle and pixel proof. |
| 5 | Screen a build option tied to a profiled hotspot. **WebKit configuration**. | FW4 already uses the minimal optimized release configuration. Screen an option only with a prediction tied to a measured path. A further gain is unproven. | Medium effort and compatibility risk. Check ABI, stock firmware loader and code generation. | Measure code size, startup and PSS. Low maintenance for a supported recipe option. Conditional Kobalt candidate after a stable device win. |
| 6 | Reuse fragmented layout state across document loads. **WebCore architecture**. | The single pass is expensive. The measurements have yet to establish reusable state across spine DOMs and styles. | Very high effort and risk across invalidation and pagination. | Likely greater retention and ongoing maintenance. Poor fit for a Kobalt-specific patch. Defer to upstream research. |

The representative long fixture had zero widow restarts. A synthetic
fixture forced 16, and removing them barely changed layout CPU.
Simplifying synthetic selectors reduced style CPU, with no basis for
rewriting publisher CSS. Warm embedded-font navigation reused resource
bytes and still shaped each new document. Keep rendering updates and
readiness in the follow-up controls.

### Follow-up milestones

1. Reproduce the Forma stock first-traversal, revisit and retained
   controls. Keep initial open separate. Record phases, fingerprints,
   serialized anchors and combined PSS.
2. Audit source geometry and image eligibility independently. Review
   each Kobalt change separately after a matched physical reduction
   with equivalent rendering, navigation and readiness.
3. Profile the named WebCore layout and paint paths if the dominant
   costs persist. Validate one small invariant at a time with body
   columns, a single WebView and the existing snapshot barriers.
4. Repeat under Nickel with the same book and display settings, check
   memory headroom and older FW4 loading, and compare distributions
   across fresh sessions before selecting a production candidate.

## Reproduce

Build the pinned renderer and generate the fixtures using the
[cold-spine instructions](WPE-DOM-M0.md#reproduction). Use distinct
foreground spine loads and fresh XDG profiles. Separate initial opening,
first traversal, revisits, wrap and same-spine turns. Collect the
renderer diagnostics through a drained FIFO and join monotonic times by
PID and request ID.

On Linux, use a matched control and sample the probe with this event
configuration. Add a cycle run when the host exposes hardware counters.

```sh
KOBALT_WPE_PERF=1 perf record --all-user --user-callchains --clockid mono \
    -e cpu-clock:u -F 799 --call-graph dwarf,8192 -o long.data -- \
    wpe-footprint-probe RENDERER --cold FIXTURES/long --source-pages 2>trace-fifo
perf script -i long.data --ns -F comm,pid,tid,time,event,ip,sym,dso,period
```

For FW4 use the [minimal release build](WPE-M8-validation.md#build-and-staging).
The existing unstripped link outputs can provide separate function
symbols for their matching installed ELFs. Preserve the binaries and
debug links together. For file and line data, configure a separate
entry with `CFLAGS='-g2 -gdwarf-4'` and `CXXFLAGS='-g2 -gdwarf-4'`.
Keep minimal mode and Release `-O2 -DNDEBUG`. Install before stripping,
save sidecars with `objcopy --only-keep-debug`, and add
`.gnu_debuglink` to the staged binaries. A Skia object check verified
DWARF 4 emission with the FW4 release flags. The function-symbol pair
matched fingerprints and serialized page metadata under emulation.
Full DWARF runtime performance parity remains unverified. The Forma
phase comparison used matched optimized trace and stock builds.

Compare body columns with continuous layout to isolate incremental
fragmentation costs. Keep the instrumentation and diagnostic layout
changes in separate experimental builds.

### Evidence and matched comparisons

The [PAG3 pagination investigation](WPE-PAG3.md) reestablishes matched body-column
and native-pagination controls on the rebased reader. Its
[PAG3.5 follow-up](WPE-PAG3.md#pag35-performance-investigation) attributes the
retained-turn native increment to a redundant pagination background fill and
measures an opt-in zero-gap suppression. It preserves both paints and freshness
barriers; broader paint sharing remains a separate, higher-risk candidate.

The investigation bundle contains the frozen revision and build
provenance, the per-session traces and frame records, and the native
flame graphs. Start with its README. The measurement recipe uses the
existing footprint probe, monotonic renderer trace, FIFO collector
and process-tree memory sampler.

Build the WebKit phase patch in separate optimized outputs using the
WP2 BUILD.txt and METHOD.txt. Run stock, instrumented with recording
disabled, coarse recording, and detailed recording in matched fresh
sessions. Keep WebKit helpers, fixtures, font state, viewport and
Kobalt outputs fixed. Apply the WP3 navigation diagnostic patch only
when reproducing the causal screen. It has its own build instructions.

Use the WP4 METHOD.txt and device scripts for the standalone and
Nickel measurements. Decode the stopped WebProcess phase binaries
with the included decoder. Compute the Forma first-traversal table
with the bundle's summarize-forward.py using the extracted WP4
results directory. Use a separate row for each operation and keep
inclusive scopes, per-thread CPU and handoff wall time distinct.
