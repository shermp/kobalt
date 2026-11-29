# WPE WebKit internal profiling

The production reference is `e418916e34d569d76e373736767cd93431124275`.
It uses one WebView, body columns with final-column padding, the guarded
DOM-M5 appearance and source scans, all-image readiness and the two-frame
snapshot barrier. WPE WebKit 2.54.2 is pinned by the release archive SHA-256
`f3284e19e47fcb5ac8c63c2e1c113dbd65b2423eb8a545f5b345707829004f56`
and the patches in `dependencies/webkit/patches/`.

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
for timing and detail mode for text call counts. Physical timing
and overhead remain unmeasured.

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
    wpe-footprint-probe RENDERER --cold FIXTURES/long 2>trace-fifo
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
Full DWARF runtime performance parity and physical validation remain open.

Compare body columns with continuous layout to isolate incremental
fragmentation costs. Keep the instrumentation and diagnostic layout
changes in separate experimental builds.
