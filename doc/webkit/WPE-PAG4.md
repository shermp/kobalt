# WebKit native pagination adoption

## Scope and status

PAG4 follows the approved [PAG3 recommendation](WPE-PAG3.md#pag37-architectural-recommendation)
on `feature/webkit-pag3`, which descends from `feature/webkit-snapshot-engine`
and contains the approved PAG3 commits through `0f9f5dbf`.
PAG4.0 is committed as `34526901`, PAG4.1 as `4b4cb92e` and PAG4.2 as `44654f02`.
PAG4.3 is committed as `87ebc3e4` and promotes spread geometry into the reader
request. PAG4.4 regression and device validation is in progress. The user authorized
continuing and committing validated milestones without further approval stops.
The production retained renderer now defaults to native page semantics.
Blaze remains the default engine.

Native pagination, viewport margins, spreads, engine selection and supported
F2 through F4 appearance and reader controls are integrated. F5 source progress,
percentage navigation and publisher navigation are implemented; publisher labels,
main-text boundaries and the remaining navigation work are in progress. Repeated physical validation
precedes removing the body-column production implementation. No device deployment
or profile mutation is needed for PAG4.0.

## Selected dependency patches

`dependencies/webkit/configure-native.cmake` and `configure-fw4.cmake` delegate
to one `configure.cmake`. Both always select these pagination changes:

| Patch | Production behavior |
| --- | --- |
| `wpe-pagination-api.patch` | Thin GLib API for existing pagination settings and the explicitly nonauthoritative cached count. |
| `wpe-pagination-invalidation-experiment.patch` | Invalidates root fragments when pagination geometry changes. The existing filename is retained; the patch is now selected by the production recipes. |
| `wpe-pagination-background.patch` | Omits the redundant native pagination fill only when conservative, computed paint conditions establish opaque root-canvas coverage. |
| `skia-installed-font-variations.patch` | Shares native variation-coordinate calculation between installed and embedded fonts, so installed variable fonts honor weight and explicit optical size. |
| `hyphenation-dictionary-path.patch` | Adds a relocatable dictionary directory to the existing native LibHyphen provider. |

The screen `@page` proof and PAG3 phase instrumentation are excluded. Asking
the production recipe for the screen-margin proof fails before source preparation.
The old experimental background patch remains only for reproducing PAG3; the
production library does not read `KOBALT_WPE_SKIP_ZERO_GAP_FILL` and contains
no PAG3 phase hooks. Upstream JSC sampling-profiler build options are unchanged;
this milestone does not enable recording or add a profiling path.

### Paint coverage guard

The optimization requires all of the following at paint time:

- The main frame is nontransparent, its base color is opaque, the document is
  not printing, and root/base background painting has not been suppressed.
- The root canvas background rectangle contains the dirty rectangle.
- A single known outer fragment set exists and its actual gap is zero.
- Page scale is one. The HTML renderer satisfies WebCore's existing root
  obscuration checks, with no containment, mask, filter, backdrop filter,
  clip path, legacy clip, reflection or blending effect.
- The HTML background color is opaque. Both its background layers and the
  actual canvas owner's layers use unclipped border-box, normal blending and
  no background image.
- The canvas background owner is the HTML renderer or the native anonymous
  flow, whose root-canvas painting includes the opaque base color.

Native pagination inserts that anonymous flow ahead of the HTML renderer.
Requiring canvas ownership by the HTML box alone rejected every ordinary native
paint. Source inspection and an isolated diagnostic build identify the actual
owner; the final guard recognizes it without changing publisher DOM or styles.
`BackgroundPainter::paintRootBoxFillLayers` uses the view's canvas rectangle;
its base-color path paints that rectangle with `CompositeOperator::Copy`.
The guard retains the original fill whenever coverage is not established.

Transparent views, transparent/translucent HTML backgrounds and effected roots
therefore retain the fill. Nonzero gaps and missing/multiple fragment sets also
retain it. The patch does not implement exposed-gap painting, remove snapshot
barriers, cache painted pixels or add an image copy. Gapped-spread optimization
remains PAG4.3 work.

## Build identity and packaging

Use the existing WPE tools image pinned by digest in [FW4 source builds](WPE-M1.md#fw4-source-builds).
Pass its identity as `KOBALT_WEBKIT_BUILD_IMAGE`; native builds use its native
Linux compiler/dependencies and FW4 uses the prepared cross toolchain and
GLib/text/runtime prefixes. Never compile Qt here.

The output key covers the target architecture, pinned source, toolchain/prefix
paths, image identity, CMake, compiler environment/release flags, recipe options
and selected patch bytes. Published dependency-cache entries remain read-only.
`patches.sha256` records only applied patches; `build-identity.txt` records the
key and build inputs. Source preparation uses the checksum-pinned archive.

Inside that image, with the checkout at `/work` and cached downloads at
`/dependency-cache`, configure the native dependency with:

```sh
KOBALT_DEPENDENCY_CACHE=/dependency-cache cmake \
  -DKOBALT_WEBKIT_BUILD_IMAGE="$image" \
  -DKOBALT_WEBKIT_OUTPUT=/work/build/webkit-native \
  -P dependencies/webkit/configure-native.cmake
```

For FW4 use the same command with `configure-fw4.cmake`, a different output,
`KOBALT_WEBKIT_MINIMAL=ON`, and the toolchain/prefix arguments in
[WPE-M1](WPE-M1.md#fw4-source-builds). Preserve the semicolon-separated prefix
list as one shell argument. Build and install the printed entry:

```sh
cmake --build "$entry/build" --parallel 2
cmake --install "$entry/build" --strip
```

`platforms/webkit/footprint/package-fw4.sh` verifies the recorded patch hashes
before creating the output. It includes only those patches, both recipe files,
build options and identity, ELF inventory, notices and the bundle checksum
manifest. It no longer ships unrelated experimental patches as apparent build
inputs. Existing entries without the new provenance must be rebuilt or have
an independently verified incremental-build provenance record; do not manufacture
an identity for an unrelated runtime.

## PAG4.0 validation

Raw outputs and build logs are in `build/pag4/pag40/`. Incremental native and
FW4 compile/link reuse this worktree's owned SDK sources/objects. Fresh native
and FW4 configuration separately applies the production patches to the pristine
cached archive. Applied-source comparisons tie the reused builds to those
selected sources. No clean compilation of every unchanged WebKit object is
claimed. SDK and Qt libraries themselves are not sanitizer-instrumented.

| Check | Evidence and result |
| --- | --- |
| Production recipes | Both pristine-source configurations succeed; selected patch manifests and source files match the incremental inputs. |
| Native/FW4 build | Selected patches compile and link. Native helper-directory override is aligned with FW4. |
| Background regression | `paint-audit/` compares the frozen PAG3 runtime and the candidate across opaque/transparent views, plain/effected roots, viewport/leaf/gap transitions and first/final spreads. Pixel, style, geometry and count parity pass. |
| Guard activation/rejection | `guard-audit/` uses a separately instrumented diagnostic library: ordinary opaque light/dark paints take the shortcut; transparent views/backgrounds and effected roots do not. Production libraries contain no diagnostic hook. |
| PAG3 correctness | `build/pag3/pag34/pag40-production/` matches a current-probe frozen-runtime control in `pag40-baseline/`. Publisher breaks, overflow, nested content, tables, source restoration and typography reflow retain the baseline findings, including known failures. |
| Real client | Normal and ASan/UBSan BookClient/compositor checks pass for body, native pages and native columns, including margin placement, queries, preview and rollback. Logs are in `pag40/host*-validation.log` and `build/pag3/pag32/pag40-production*`. |
| Native/FW4 execution | `build/pag3/pag36/pag40-sdk-{native,arm}-{single,spread}/` runs the existing 29-frame workload with the frozen renderers and selected SDK. Full frame/source records match PAG3; helpers are reaped. FW4 execution uses the copied stock loader under Cortex-A9 emulation. |
| Packaging | `package-final/` builds the FW4 validation bundle and verifies its manifest. It records incremental-build provenance; it is not deployed. A tampered patch hash is rejected before output creation. |
| Transport/source tests | Existing WPE peer and source-location CTest checks pass. |
| Repository checks | Source guards, formatting, shell/JavaScript syntax and whitespace checks pass. No allowlist changes. |

Reproduce the focused paint check after building `wpe-pag3-spreads`:

```sh
sh platforms/webkit/pagination/run-paint-guards.sh \
  "$baseline_prefix" "$candidate_prefix" "$fresh_output"
node platforms/webkit/pagination/verify-paint-guards.mjs "$fresh_output"
```

The SDK's baked helper prefix must remain available for the historical baseline;
mount only this worktree's owned input there. The isolated diagnostic adds a
`pag4-paint-skip <root-id>` print immediately before the guard's successful return;
`verify-paint-guards.mjs OUT --diagnostic` also checks admitted/rejected fixture
paths. That print is absent from the production patch and normal binaries.
Initial overrestrictive-guard runs and failed setup/configuration attempts remain
excluded evidence, rather than being substituted for the final cohorts.

## PAG4.1 production retained renderer

The normal `wpe-book-renderer` now compiles native pagination by default.
It uses automatic single-page length, page-break semantics
(`setPaginationBehavesLikeColumns(false)`) and final-extent padding. DOM-derived
geometry, source positions, query translation, retained layout, frame publication
and rollback remain in place. WebPageProxy already suppresses unchanged setters
before IPC; no duplicate application cache was introduced.

`KOBALT_WPE_BODY_COLUMN_CONTROL=ON` builds the temporary comparison renderer.
`KOBALT_WPE_PAGINATION_CONTROLS=ON` admits experimental page-length, break-semantics
and padding overrides for diagnostic builds only. Normal builds ignore those
old environment overrides. The old `KOBALT_WPE_NATIVE_PAGINATION_EXPERIMENT`
cache option is rejected with a migration message; remove it with CMake `-U`.
The PAG3 baseline builder uses the explicit comparison options. These controls
remain temporary until PAG4.5, not a new user-facing engine setting.

The retained fixture now follows the same native/control build selection.
Its colored swatches require the matching paged/scroll media query, and its
half-height blocks fit together unless the selected page/column break is
honored. Existing assertions still cover source queries, delayed resources,
publication isolation, cancellation, reflow, chapter restore and preview rollback.

Validation logs are in `build/pag4/pag41/`:

- Native and FW4 renderer/fixture builds pass at Release `-O2`.
- Native production and explicit body-control fixtures pass. The production
  run deliberately sets the old column/padding overrides to prove they cannot
  switch its page semantics or disable alignment.
- The FW4 production fixture passes under Cortex-A9 emulation and the copied
  stock loader, including the same override-rejection check.
- The promoted native fixture passes ASan/UBSan. The prepared WPE/Qt libraries
  remain uninstrumented; leak detection is disabled for this scoped check.
- The actual headless reader passes Standard and Zen opening, forward/back
  return, bookmarks, search and shutdown under strict main-thread guards.
  The first full-reader attempt lacked the Qt SQLite plugin in the smaller
  local runtime closure; staging the existing prepared SDK plugin fixes the
  test environment. No application or Qt source workaround was added.
- Source checks, changed C++ formatting, shell syntax and whitespace checks pass.

The current application test binary is reused because this milestone changes
only the separate renderer and its fixtures. There is no new physical-device
or performance claim. Full feature/device regression remains PAG4.4; the next
increment integrates viewport-managed margins through the actual reader.

## PAG4.2 viewport-managed margins

Opening projects the existing global/book margin settings into the WebKit session
using the existing density conversion. Subsequent supported margin changes reflow
around the confirmed source location. Negative, fractional and out-of-range margins
are rejected before dispatch; the BookClient viewport also rejects empty content.
No margin CSS or additional renderer styling setting is introduced.

Each confirmed reader frame carries the full body size, content origin and paper
color alongside the leased content image. Painting, image damage, refresh-quality
regions, resize readiness and navigation thumbnails use that geometry. The smaller
snapshot is drawn directly at its origin. The existing BookClient viewport remains
the sole coordinate conversion for links, words, ranges and annotation geometry.
Pending settings cannot reposition the old frame or its marks. Blaze retains the
full-image placement through the empty-geometry fallback.

Bounded page previews include margins and full-body aspect without allocating an
intermediate full-body reading image. Preview rollback preserves the confirmed frame
and source position. Current WebKit paper is white; the shared painter supplies white
gutters even under dark chrome. Real dark reading and shared appearance controls
remain the later feature milestones, rather than being claimed by this increment.

Evidence is in `build/pag4/pag42/`. The actual reader margin regression uses the
production renderer and strict main-thread guards, checks density-converted and
independent margins, reflow/source restoration, margin rejection, preview rollback,
and search-range-to-word coordinates. Initial and edited reader captures were
inspected. The shared reading/menu/text/layout captures match the unmodified
PAG4.1 originals byte for byte, preserving their typography, alignment and spacing.
Screen review round 1 preserves the captures and queues the reading page; user
feedback remains pending under the standing unattended approval.

The same actual-reader regression passes with the repository's ASan and UBSan
vptr/integer-division checks, with leak detection disabled for this scoped run.
Prepared Qt and WebKit libraries remain uninstrumented. Standard and Zen reader
opening, navigation, bookmarks, search and shutdown also pass with the integrated
margins. Qt5.2 syntax checks and source guards pass. The quick native suite passes except
for an initial evaluation-lock self-test timeout in a container without an init
process. That test passes in isolation with `--init`, which reaps its background
children. The failing first log is preserved. No production lock code or timeout
was changed. Full application/device regression remains PAG4.4.

Cache compatibility was reviewed: this change uses the existing saved settings and
viewport/layout identity. It changes neither parsed content nor saved-data formats.
No cache policy bump or user-data invalidation is needed.

## PAG4.3 production spreads

The render request now carries one or two leaves and a bounded pixel gap. The internal
socket wire version is 2; host, probe and renderer binaries must be built together.
Malformed leaf counts, impossible content widths and noncanonical single-page gaps
are rejected before a WebView is touched. Saved reading formats are unchanged.

The reader uses the existing `columns`, `two_columns_landscape` and
`column_spacing_percent` settings. Automatic selection uses the full reading body's
orientation. The spacing remains a percentage of the current reading font size,
matching the existing setting's units. Actual leaf count and gap belong to the confirmed
frame. Preview requests use those confirmed values, and retained layout comparison
includes both fields. Changes reflow around the current source anchor.

Production renderers ignore the old `KOBALT_WPE_SPREAD_PAGES` and
`KOBALT_WPE_SPREAD_GAP` overrides. Explicit pagination diagnostic builds retain them
for historical PAG3 reproduction. The temporary body control uses its existing body
style with layout variables; its extra prototype stylesheet has been removed.
Each spine item starts a new spread, with the final unpaired leaf kept empty.
Continuous cross-spine pairing and an optional internal-chapter alignment override
are not implemented by the single-spine retained model. The native publisher break
behavior, including PAG3's consecutive-break limitation, remains in effect.

The actual reader regression passes for LTR and RTL, including odd final spreads,
word queries in both leaves, forward/back return, chapter crossings, preview rollback,
gap changes, real window rotation and a manual single-page override. It preserves a
middle source position through those layout changes. The same checks pass with the
body control and with the repository's ASan/UBSan checks. Native and FW4 retained
fixtures pass, including wire-boundary rejection checks; FW4 runs under the copied
stock loader and Cortex-A9 emulation. The existing plain and real-WebKit Qt6 frame-pool
stress checks pass with wire version 2, including leases, cancellation, crash recovery
and pool retirement. Standard and Zen reading-menu checks also pass. Qt5.2 syntax
and source guards pass. The shared
Blaze quick-suite and screen-comparison results from PAG4.2 are reused: this increment
changes only WebKit behavior. Raw evidence is in `build/pag4/pag43/`.

### Gapped background investigation

The selected SDK's `RenderView::paint` explicitly supplies the background between
fragmented columns. `RenderMultiColumnSet::collectLayerFragments` intersects each
flow-thread portion with an overflow clip, then applies progression, block-flip and
writing-mode transformations. `columnRectAt` alone is not the physical paint coverage
in the root view. Subtracting a viewport-level gap from the full fill would therefore
need an additional, proven mapping of covered root-background fragments and dirty
regions, including RTL, vertical writing and incomplete final spreads.

No gap-only patch is promoted without that coverage proof. The existing opaque
zero-gap guard remains unchanged, including for two-leaf layouts without a gap.
Nonzero gaps retain the original full fill. This leaves the known performance limit
explicit while allowing production single-page and spread integration to proceed.

### Performance comparison

The retained workload uses frozen, matching `-O2` native/control/probe binaries and
the normal PAG4.0 SDK, with instrumentation disabled. It runs under the existing
cross-worktree performance lock on CPUs `0-3`, with three trials and alternating
variant order. Complete frame/source records are deterministic within each variant;
long-flow records also match between native and control. Alice retains its expected
native publisher-break differences. These are native Linux submission-to-frame
measurements, not physical Forma or optical panel latency.

| Fixture and layout | Body turn median / p95 | Native turn median / p95 | Native median ratio |
| --- | ---: | ---: | ---: |
| Long flow, single | 23.817 / 34.147 ms | 23.685 / 35.279 ms | 0.994 |
| Long flow, spread | 22.292 / 33.419 ms | 23.916 / 34.719 ms | 1.073 |
| Alice, single | 24.068 / 33.027 ms | 23.890 / 31.377 ms | 0.993 |
| Alice, spread | 24.588 / 32.604 ms | 25.474 / 31.828 ms | 1.036 |

PAG3's larger physical Forma spread penalty remains unresolved by this Linux result.
PAG4.4 must measure the production reader on hardware before drawing that conclusion.
Raw cohorts are `build/pag3/pag36/pag43-{single,spread}-trial{1,2,3}/`; the combined
summary and binary hashes are in `build/pag4/pag43/`.

`profile.cmake` now forwards `PAG3_PROFILE_PROBE` so the caller selects a probe that
matches its renderer's wire version. The default historical probe path remains
available. The probe accepts `KOBALT_WPE_PROBE_COLUMNS=1|2|auto` and
`KOBALT_WPE_PROBE_GAP` in pixels. The portable performance runner supplies those
host-side values alongside its historical overrides. Summarize a production/control
cohort with `summarize-performance.mjs DIR --variants=control,pages`; the default
still requires every historical variant and fails on an incomplete cohort.

## PAG4.4 regression validation in progress

The full native suite ran with `KOBALT_TEST_ALL_VARIANTS=1`. It exposed a shared
painter regression: a full-page image dimension change was incorrectly treated as a
reader-geometry change, suppressing a requested strong refresh. Viewport/body changes
still suppress page animation, but reader geometry now keeps its original role in
refresh classification. The existing strong-refresh regression passes normally and
under ASan/UBSan. All affected UI, display and viewport checks pass with all variants,
and actual WebKit margin/spread checks pass normally and under sanitizers. Unaffected
results from the full run are reused; its original failure log and JUnit remain in
`build/pag4/pag44/`. The passing area selection has its own validation record.
Qt5.2 syntax and source guards pass for the correction.

Qt5 and Qt6 full SDK compile/link, Pewter and packaging checks pass, including
refreshed host packages after the painter correction (`9df9011a`). The native full run and SDK checks are distinct from the earlier
renderer-only ARM execution. No allowlist change or saved-data format change is needed.

Fresh private VirtualNickel instances pass book opening, forward/back navigation,
font-size reflow, live landscape/portrait geometry, spread navigation, suspend/resume,
renderer termination followed by recovery on input, and clean reader shutdown.
The profiles are Sage FW4 4.38.23852 and Libra Colour Qt6 6.0.274403. A new accepted
WebKit frame gates each render action; live widget geometry checks rotation because
routine diagnostic state files are snapshots unless live reporting is enabled.
The original timeout while waiting for stale geometry is retained as test-driver
failure evidence, alongside the successful live checks.

Initial Qt6 startup failed before WebKit because a QSaveFile commit reported
`Invalid cross-device link`. An isolated Qt-only probe reproduces this with
VirtualNickel's duplicate onboard bind mounts. A small private QEMU prefix fixes the
save but omits Nickel firmware configuration, so it is not acceptance evidence.
The successful instance retains the normal firmware prefix and replaces only its
private duplicate storage mount with a symlink to the same onboard mount. The
isolated atomic-save probe and the complete reader checks then pass. No Kobalt,
Qt SDK or tracked VirtualNickel source workaround was added. Shared firmware caches
were unchanged. All task-created virtual devices and private system volumes were
deleted through VirtualNickel's CLI, with evidence copied to this worktree.

Physical Forma validation is in progress. The current host and renderer bundle are
staged in an excluded task-owned cache directory, with a private profile. Temporary
application bind mount exposes the test profile and package. The bootstrap is a
regular temporary file, with the original saved beside it: a single-file bind mount
correctly prevented its required safety rename and was rejected as a test setup. A device-side deadline is installed to restore the original mounts, host and
watchdog if the host agent disappears. The user restarted the device before that
deadline, so this supervisor was not validated as a complete recovery mechanism. An owned Alice fixture, matching PAG3's chapter
content, is imported through Nickel's normal workflow. No live profile is opened
through an external SQLite connection.

The first production single-page Forma scenario records complete accepted-input,
paint and flush pairs. A controlled single-page body/native pair also completes:
median input-to-paint is 204.604 ms for body columns and 204.175 ms for native;
p95 is 227.679 and 252.890 ms respectively. This is one trial, with the same
46-pixel font and explicit margins, not the planned repeated performance cohort.
These are software paint/flush timings, not optical panel completion.

Early driver attempts were rejected before measurement for asynchronous session
cleanup, an unverified library transition, and a retired global columns preference.
A title check against framebuffer pixels also proved insufficient: Nickel can
retain an earlier screen during restart. Two setup attempts opened the same user
book without turning it; the URI assertion stopped both before measurement.
The first was closed normally, WebKit explicitly skips native position writeback,
and its original visible percentage was unchanged. The second occurred during
spread setup; SSH connectivity was then lost before closure/restoration could be
confirmed. The cause is not established. No spread samples were accepted.

After the user restarted the Forma, the original profile/application directory was
visible again and its original renderer-launcher hash matched. The bootstrap had
safely declined the old package layout. The preserved original plugin was restored,
then one clean restart loaded the original reader. Its hash matches the original,
the normal watchdog runs, and no test renderer helpers remain. The test EPUB was
removed and Nickel's normal full rescan restored the original library count and
visible reading percentages. The task payload and temporary menu entry were removed.
No live profile was inspected through SQLite.

Recovered diagnostics continued after SSH was lost. They contain repeated firmware
suspend failures for `mmc2:0001:1` (error -38), with no recorded memory-pressure or
main-thread-guard violation. This does not establish the connection-loss cause.
They also record later forward/back input returning the unintended book to column
zero before a menu opened; native WebKit position writeback remained disabled.
The private diagnostics archive and restoration checks are in `build/pag4/pag44/`.

PAG4.4 remains open because controlled physical spread acceptance and the repeated
performance cohort are unfinished. Do not remove the comparison path yet. Avoid
restarting Nickel repeatedly or relying on an unchanged framebuffer as proof of UI
readiness. Future temporary deployments must also restore the original installation
on a reboot; the bootstrap's real safety rename rules out a single-file bind mount.
Host work on the independent engine-selection model continues without further
hardware inputs.

## Engine selection integration in progress

`4426761c` separates renderer availability from the profile's engine preference.
The shared System > Engine section now offers Blaze and experimental WebKit, with
the existing row and choice-sheet typography. Engine changes apply at the next
opening. Selecting WebKit disables the separate Blaze mode control while retaining
its value. Blaze's Hybrid, More accurate and Fast modes are available independently
of Debug mode, as requested by the adoption plan.

The new real-renderer lifecycle check opens a default Blaze session even when a
renderer is available, retains it, then explicitly opens WebKit and verifies that
the old publication resources are released. It passes normally and under ASan/UBSan,
alongside margin and spread checks. The quick native suite, targeted opening and
settings checks, Qt5 syntax and source guards pass. These checks use prepared SDKs;
Qt and WebKit libraries remain uninstrumented by the application sanitizer build.

The original System page and mode sheet were captured before UI edits. The new
selector reuses their font, caption alignment, padding, divider and modal controls.
Normal and large interface captures and a focused screen-review round are in
`build/pag4/f0/` and `build/review/`. Earlier captures and feedback are preserved;
no user review verdict is inferred.

Failed WebKit openings now offer **Open with Blaze** in the shared Library error
dialog and Kobo opening dialog. Acceptance retries the retained book request once,
including a requested passage, without rewriting the selected engine. Cancelling
does not open the book. The next ordinary opening still uses the saved selection.
The explicit developer renderer override retains precedence and does not offer
this retry. Interface resizing keeps an already recovered Blaze document rather
than applying the profile's WebKit selection mid-session. Configuration-file
recovery remains documented in [Engines](../engines.md#experimental-webkit-reader).

Headless checks pass normally and under ASan/UBSan for Library actions, passage
restoration, resize and the opening dialog. Library bookkeeping is restored when a
failed opening has already drained. The quick native suite and source guards pass;
the final bookkeeping adjustment reuses unaffected results and reruns the recovery
and Library checks. Pewter covers the Kobo callback's single-consumption and
cancellation contract. Both prepared Kobo
SDKs compile and pass Pewter. The ordinary Library gallery passes with the new
error scene. Scene-filtered runs hit the existing scanning-animation assertion;
the focused review reuses the successful case captures with unchanged filenames
and verified checksums. Failure logs are preserved in `build/pag4/f0/`.
Complete settings access from WebKit and later appearance/features remain
unfinished; physical spread validation is still pending.
Android and Kindle host bindings use the same retry API; their platform builds
have not been run for this increment. Firmware runtime recovery checks remain
pending: fresh firmware runs remained in an empty native Library after import,
before the recovery UI was reached. Failed setup evidence is retained and all
run-owned temporary devices were removed. The SDK and headless results do not
establish on-device acceptance. The Forma was not changed during this increment.

## Appearance infrastructure in progress

The host, book wire and retained renderer now share one Qt-independent appearance
snapshot for the currently supported font size, column count and inter-page gap.
Opening, reflow, queued previews and confirmed frames carry that snapshot together.
The host and renderer use the same bounds checks, and retained-layout identity
compares the complete snapshot. Confirmed font size is read from the accepted
frame's snapshot rather than a separate requested-value capture. Outer margins
remain content-viewport geometry.

This first F1 increment keeps the existing wire bytes and version, so it requires
no WebKit SDK rebuild or rendering-cache invalidation. Future appearance fields
will need an explicit protocol compatibility change. Additional typography,
preset editing and full settings access remain unfinished.

Native and FW4 ARM retained fixtures pass, as does the body-column control. The
retained renderer and actual reader pass ASan/UBSan checks; the actual reader also
passes normally through engine switching, margins and LTR/RTL spreads. Quick native
tests, Qt5 syntax and source guards pass. Historical RTL fixture hashes differ with
the current fallback-font environment, including for the unmodified `b99b658e`.
A paired run of that exact commit and the candidate has identical fixture pixels;
the historical baseline is preserved. Logs and the paired comparison are in
`build/pag4/f1/`. This increment does not establish new physical-device acceptance.

Confirmed WebKit font edits now save through the shared appearance writer without
a page turn. Only an explicit confirmed font change updates the book's font size;
an opening clamp alone leaves the saved input intact. Global margins, automatic
landscape spreads, column spacing and last-used font size use the same coalescing,
retry and asynchronous close-draining path. Partial last-used text updates retain
Blaze-only settings, and book writes preserve unknown source companions and other
saved fields. Temporary typography does not enter either saved appearance.
Confirmed frames also keep the requested settings that produced them, including
layout choices whose immediate effect depends on orientation.

The actual-reader persistence regression passes normally and under ASan/UBSan,
including reopening, last-used defaults, storage failure and explicit retry.
Affected Blaze appearance/close checks, quick native tests, Qt5 syntax and source
guards pass. These results reuse the unchanged renderer validation above; no SDK
or saved-data format changes were needed. Evidence is in
`build/pag4/f1/persistence/`.

The count cache now follows the confirmed content size, supported appearance and
publication generation. Request revisions alone do not discard previously observed
spine counts. A real font, gap, column or viewport-size change still invalidates
them. The LTR/RTL regression reproduces the lost count with the old rule, then
passes normally and under ASan/UBSan with the fix. Qt5 syntax and source guards
pass; unchanged Blaze quick-suite results from the persistence increment are reused.
Evidence is in `build/pag4/f1/count-identity/`. This changes only the in-memory cache
and does not resolve the existing authoritative-count limitations.

## Basic typography integration in progress

Line spacing now travels through opening, reflow, confirmed frames, per-book
storage, last-used defaults and reopening. The existing 100–300% range is validated
on both sides of the socket. The retained renderer uses a locale-independent,
unitless CSS ratio on ordinary text containers. Zero in the renderer's standalone
appearance contract retains publisher spacing; the reader sends its resolved
Kobalt setting. Font and spacing edits save independently, preserving an unchanged
clamped font input and other unsupported text settings. Missing book fields capture
inherited values, so changing global defaults later does not restyle that book.

The transport's malformed-peer test derives its unsupported version from the
current protocol instead of a fixed literal. The current family contract is
described below.
No SDK library or saved-data format change is required. WPE has no serialized
layout cache here, and confirmed appearance identity includes spacing; parser and
Blaze cache policies remain unchanged.

Alignment uses the prose classification described below to preserve
publisher-centered content. Remaining typography and shared controls remain F2/F3 work.

Actual-reader line-spacing, persistence, engine switching, margins and LTR/RTL
spread regressions pass with native pagination, the body-column control and
ASan/UBSan. Both reader and renderer frontends are instrumented; SDK libraries
are unchanged. The inherited-default persistence check also passes normally and
under sanitizers. Native and ARM retained fixtures, unchanged publisher-spacing
pixels, socket rejection/recovery and pool checks pass. Quick native tests,
affected Blaze appearance/close tests, Qt5 syntax and source guards pass.
Evidence is in `build/pag4/f2/line-spacing/`. This does not establish new physical
device acceptance.

Text size now follows the shared density-aware 6–48 pt limits when opening,
editing and using the temporary size buttons. At 300 ppi this is 25–200 pixels.
The former fixed 8–96 pixel cap also clipped valid saved sizes. An out-of-range
saved input is still preserved until an explicit confirmed edit.

The text-size increment raised the transport ceilings to
1024-pixel text and 3072-pixel gaps, with the existing viewport-fit checks retained.
The host applies its narrower physical size range. A 48 pt font's 300% spread gap
is 600 pixels at 300 ppi, beyond the old 512-pixel limit. Host and renderer must
be updated together; older peers reject the handshake. Automatic landscape
spreads and gap preferences retain their existing global storage ownership.

The actual-reader regression covers opening a saved 128-pixel font, both shared
size boundaries, the largest gap, source restoration, persistence and reopening.
It passes with native pagination, the body-column control and both frontends under
ASan/UBSan. Existing line-spacing, persistence, engine-switching, margin and spread
checks pass in those runs. Native/control/sanitized and FW4 ARM retained fixtures,
wire-version rejection, transport recovery and frame-pool checks pass. Quick native
tests, Qt5 syntax and source guards pass. Evidence is in
`build/pag4/f2/text-size/`. A bounded read-only Forma SSH command timed out after
its password prompt; no new package was deployed or physically accepted.

### Shared font catalog and family selection

The reader now supplies the shared font catalog and fallback files to WebKit.
This includes existing decoded firmware paths and the catalog's sideloaded-font
depth and priority rules. Worker-prepared temporary links expose only those files;
font bytes remain at their original paths. The renderer's exit and existing
asynchronous source drain precede cleanup of the links, XML and native font cache.
Resource-only admission remains independent of an engine and host font assets.

WebKit opts into collection-face enumeration in the shared catalog discovery.
It reuses family priority, style and axis metadata rather than hard-coding CJK
names. Each original collection is still linked only once. The default first-face
inspector behavior used by Blaze is unchanged. Regional bundled CJK faces can
therefore be selected by family through both generic fallbacks and reading overrides.

The reader regression reproduces the missing bundled SC face before this change,
then passes through generic selection, reading override, publisher-reference pixels
and reopening normally, with the body-column control and under ASan/UBSan. The
shared font-source regression passes normally and under sanitizers; quick native
tests, Qt5 syntax and source guards pass. Evidence is in
`build/pag4/f2/collection-fonts/`. Renderer, SDK and wire inputs are unchanged, so
the generic-fallback increment's retained and FW4 ARM results are reused. No
saved-data or cache-format change is required; Blaze discovery remains unchanged.

The bundle launcher honors the reader's `KOBALT_WPE_FONTCONFIG_FILE`; standalone
probes retain the bundled configuration. Native WebKit settings explicitly select
Noto Serif, IBM Plex Sans and IBM Plex Mono as generic defaults, so unresolved
desktop defaults do not choose an arbitrary newly available face. Publisher font
declarations retain precedence. The XML uses native
[Fontconfig configuration](https://fontconfig.pages.freedesktop.org/fontconfig/fontconfig-user.html).
Weight and optical-size integration is described below; shared GUI editing remains F3 work.

The real-reader font regression compares a catalog face with the same embedded
font and compares each generic default with its named face. It also checks cleanup
after closing. These and the existing size, spacing, persistence, engine-switching,
margin and spread checks pass normally, with the body-column control and under
ASan/UBSan. Reader and renderer frontends are instrumented; SDK libraries are not.
Native/control/sanitized and FW4 ARM retained fixtures pass, with standalone fixture
pixels unchanged from the size increment. Quick native tests, Qt5 syntax and source
guards pass. The quick suite exposed a null engine access in the first font-input
handoff; the existing resource-only admission regression reproduced it under ASan
and passes after font inputs were made explicit. Evidence, including that failure,
is in `build/pag4/f2/fonts/`. Physical font acceptance remains pending.

Family choices now travel through opening, reflow, confirmed frames, per-book
storage, last-used defaults and reopening. Empty selects Publisher Fonts. The
host resolves catalog names and existing aliases without replacing the saved
input. An unavailable saved family displays the configured default, then Libron,
then publisher fonts if neither is available. An explicit unavailable choice is
rejected. The displayed `text_font_face` stays separate from the saved name.

The native user stylesheet overrides ordinary body text and inline spans while
excluding heading, code, MathML and SVG subtrees. Normal user rules prevent those
roots inheriting the body override while allowing their author declarations to
take precedence. Removing the family restores publisher styling. Font names are
quoted and escaped as CSS strings, not interpolated as declarations.

The family increment used a 76-byte book request header and wire version 6 for
UTF-8 reading and generic-family names. The variable-axis draft extends these to
82 bytes and version 7; alignment extends these to 83 bytes and version 8.
Paragraph settings, hyphenation, palette and publication language use a 93-byte
header and version 9. Language is bounded separately to 128 ASCII bytes.
The 2048-byte name ceiling accommodates the existing
512-character setting; the packet ceiling is 16384 bytes so the largest URI,
source anchor and all family names fit
together. Resource chunks remain 4000 bytes. Malformed UTF-8, control characters,
oversized names and older peers are rejected. Host and renderer must be updated
together. Confirmed appearance identity includes the resolved family, so real
changes invalidate learned counts. No SDK library or saved-data format change is
needed; WPE has no serialized layout cache here and Blaze cache policy is unchanged.

Actual-reader family selection, publisher restoration, cross-spine count
invalidation, last-used inheritance, reopening, unavailable inputs and legacy
aliases pass with native pagination, the body-column control and ASan/UBSan.
The selected-font frame matches a publisher-styled reference containing headings,
nested code, MathML, SVG and inline font declarations. Native/control/sanitized
and FW4 ARM retained fixtures pass malformed-name, maximum-packet and CSS-escaping
checks. Existing reader cases, quick native tests, Qt5 syntax, source guards,
transport rejection/recovery and frame-pool checks pass. SDK libraries remain
uninstrumented. Evidence is in `build/pag4/f2/font-family/`; physical acceptance
remains pending.

Read-only Forma checks work through an authenticated login shell with a PTY and
script input. Direct SSH exec requests authenticate and are accepted but do not
return output or an exit status before the timeout. The login-shell preflight
confirms FW4 4.38.23852 and the unchanged original plugin and launcher checksums.
No candidate was deployed. Connection diagnostics and the preflight output are
kept with the family evidence; no password is stored there.

### Global generic-family fallbacks

The shared `serif_font_face`, `sans_font_face` and `monospace_font_face` choices now
travel through opening, reflow, confirmed frames, global saving and reopening.
They use native WebKit default, serif, sans-serif and monospace settings, updated
only when the resolved names change. The complete appearance snapshot also carries
them through preview rollback, layout reuse and count-cache identity.

Without an override, publications without admitted embedded fonts use the shared
bundled defaults: Libron, Legible Next (IBM Plex Sans when unavailable) and IBM Plex
Mono. An admitted embedded font retains native publisher serif and sans-serif
defaults across the publication until the user supplies an override. Named and
embedded publisher faces retain precedence. Code uses the chosen monospace family
under an explicit reading font as well.

These choices remain global, outside book typography and last-used text. Existing
stale book fields stay intact and cannot override global preferences. An unavailable
saved name resolves to a bundled fallback while retaining the original input;
explicit unavailable selections are rejected. No SDK or saved-data format change
is required. The publication flag is derived from admitted manifest resources,
without eagerly loading fonts. It is not a count of usable embedded families.

Installed- and embedded-font reader cases pass with native pagination, the
body-column control and ASan/UBSan. Publisher-styled references verify all three
generic choices and code under a reading override. The checks cover restoration,
global persistence, stale book fields, unavailable saved names, preview rollback
and count identity. Existing reader cases, quick native tests, Qt5 syntax, source
guards, retained native/control/sanitized and FW4 ARM fixtures, maximum-payload
transport, rejection/recovery and frame-pool checks pass. SDK libraries remain
uninstrumented. Evidence is in `build/pag4/f2/generic-fonts/`. Physical acceptance
and shared GUI editing remain pending.

### Variable weight and optical size

The book request carries weight, the font's normal weight, and optical
size in its complete appearance snapshot. The host
uses the resolved catalog family's axis bounds, keeps requested values separate
from displayed clamps, and feeds confirmed edits into the existing asynchronous
appearance writer. Static fonts and Publisher Fonts deactivate these overrides.
Unsupported saved text fields remain intact. The rendering policy in
`platforms/cache-policy.cmake` advances for the dependency's changed installed-font
metrics; parsed-book and saved-data formats stay unchanged.

During full reflow an isolated-world helper restores its previous styles and
reads computed publisher styles before applying axis rules. Warm retained turns
skip the helper. Native `font-weight` controls ordinary text while authored
heavier weights and semantic bold remain available. Explicit `opsz` merges with
other publisher variation axes. Heading, code, MathML and SVG roots preserve
their original weight and variation settings through normal user rules.

The actual-reader Amstelvar regression reproduced unchanged pixels when weight
changed from 88 to 180. Temporary diagnostics established that
native computed styles change correctly. Inspection of the pinned WebKit Skia
backend found that `FontCache::createFontPlatformData` matches an installed
typeface without applying variation coordinates. Its embedded-font path does
apply those coordinates. The dependency patch extracts that existing
coordinate calculation for both paths and clones installed variable typefaces
with those coordinates. It avoids synthetic weight or slant when the applied
font has the corresponding designed axis.

Fresh native and FW4 configurations apply the selected patches to the pinned
archive and record new dependency identities. Comparisons of every selected
patched file establish parity with the worktree-owned incremental sources. Native
and FW4 WebKit compile and link successfully. The candidate libraries are staged
separately from the preserved previous SDK binaries. No Qt library is rebuilt.

The actual reader passes independent weight and optical-size changes,
publisher-reference pixels, source restoration, learned-count invalidation,
reopening, clamped-input preservation, temporary typography, Last defaults,
static-font deactivation and preview rollback with native pagination and the
body-column control. The retained fixture also verifies distinct pixels for each
axis, exact restoration and retained reuse on native, control, sanitizer and FW4
ARM runs. The ARM helper launchers select the candidate library and the pinned
Amstelvar font explicitly; stale helpers that selected the previous SDK are kept
as failed setup evidence.

The packaged FW4 renderer also passes the actual-reader axis and persistence
regression under ARM emulation with the stock firmware loader. The bundle records
the selected patch hashes, new dependency identity, ELF inventory and checksums;
the source-parity record remains alongside the package in the evidence directory.
Some upstream install destinations ignore CMake's prefix override; their owned
incremental install output is copied into the new configuration entry for packaging.

Quick native tests, Qt5 syntax and source guards pass. The actual reader and
renderer frontends pass ASan/UBSan validation. SDK libraries are not instrumented.
Failure logs, temporary computed-style diagnostics, source parity and validation
evidence are in `build/pag4/f2/variable-axes/`. Physical acceptance and shared GUI
editing remain pending; this increment does not deploy to the Forma.

### Text alignment

WebKit matches Blaze's prose override policy, as selected by the user. Left,
Justify, Center and Right override eligible prose blocks and their spans, including
publisher declarations; Publisher restores the original styles. This is not a
root-level fallback. Computed centering, heading tags and semantic heading labels,
figures, illustrations, tables, code, MathML and SVG protect their subtrees.
Leaf text blocks are marked only when they contain text and have no protected or
nested block descendants. A bare body with only ordinary text is also eligible.

The existing native style inspection handles alignment and variable axes in one
reflow pass. It restores previous reader markers before reading computed styles,
then classifies prose in linear passes before applying native CSS. Retained turns
skip the inspection. Reader styles reset `text-align-last` on eligible prose as
Blaze does. No source text or element paths change.

The alignment enum travels through the complete snapshot, version-8 book wire,
opening, confirmed frames, asynchronous per-book saves and Last inheritance.
Missing fields freeze inherited alignment; existing fields change only after a
confirmed edit. Temporary typography remains excluded. Learned counts use the
resolved alignment. No SDK, parser, persisted-layout or saved-data format change
is needed for this application-only increment.

LTR/RTL actual-reader checks compare all alignment choices against independently
authored publisher CSS, including protected content, restoration, source anchors,
preview rollback, count invalidation, reopening and temporary typography. Native,
body-column control and ASan/UBSan reader checks pass, along with quick native
tests, Qt5 syntax, source guards, retained fixtures and transport checks.
The packaged FW4 renderer passes the LTR/RTL reader checks under ARM emulation.
Evidence is in `build/pag4/f2/alignment/`. Shared GUI editing and physical Forma
acceptance remain pending.

### Paragraphs, word spacing and fragmentation

Paragraph spacing and indentation use the shared percentage-of-text-size values;
`-1` restores publisher styling. Native logical margins, padding and `text-indent`
apply to ordinary paragraphs. The existing reflow style inspection protects
headings, centered content, quotations, lists, verse, notes, decorated paragraphs
and paragraphs with publisher paper. Named scene breaks and isolated larger
publisher gaps keep their leading space. The classification restores publisher
styles before each full reflow; it does not inspect styles on retained turns.

Word spacing uses WebKit's native percentage of the font's space width. The shared
80/100/120 choices select -20%, publisher styling, or +20%. Avoid/Allow widows and
orphans request native CSS values of two/one lines; Publisher leaves author rules
intact. These requests remain subject to the fragmentation limits measured in
PAG3, particularly nested content. They do not implement a second break algorithm.

### Hyphenation and language

The shared Off/On/Publisher choices map to native `hyphens:none`, `hyphens:auto`,
and unmodified author rules. Their saved strings remain `off`/`on`/`auto`.
Missing book fields inherit the selected default and freeze through the shared
appearance writer; confirmed edits update the book and Last defaults.

Both dependency recipes enable the native LibHyphen provider. The pinned
LibHyphen library is a separate content-keyed application dependency, so adding
it does not rebuild the ICU/HarfBuzz text closure. The package carries the
upstream public US English dictionary and its notices. A relocatable
`WEBKIT_HYPHENATION_DICTDIR` adds dictionaries through the existing native scanner,
alongside its system directories. Dictionary availability determines supported
languages; unsupported locales do not silently select English patterns.

Publication language comes from OPF Dublin Core metadata and supplies a root
language only when the chapter has neither `lang` nor `xml:lang`. Existing author
language, including nested language changes, remains authoritative. Missing or
invalid publication language defaults to `en-US`. Source text and element paths
are unchanged. The new dependency and language-driven line breaks advance the
rendering policy; saved data and the serialized parser format do not change.

Read-only Forma inspection found firmware dictionaries under
`/usr/local/Kobo/hyphenDicts` and existing system-directory links. Their contents
are not copied into the package. Bundled public resources provide an independent
fallback without relying on those device-specific links.

### Dark palette

Dark mode uses native CSS ink/paper and a matching WebView base background,
including exposed pagination regions. It is excluded from layout/count identity.
Palette-only changes reuse retained layout and restore publisher styles when
returning to light mode. Full reflows reuse the existing style reads.

Graphics keep their source colors and publisher paper, including transparent
SVGs and background images. No snapshot inversion or extra full-page copy is
used. This differs from Blaze's grayscale image inversion; automatic image
inversion remains unsupported. Explicit text ink and first-letter ink follow
the dark reading palette without introducing first-letter layout rules.

### Remaining F2 validation

Fresh native and FW4 dependency builds compile and link the selected patches with
LibHyphen enabled, including their matching helpers. The FW4 bundle verifies its
patch and file manifests and includes the public dictionary and notices. Native,
body-column control and ASan/UBSan actual-reader checks pass against the new native
runtime. The packaged FW4 renderer passes the new appearance checks through the
actual reader under Cortex-A9 emulation. Independent author CSS comparisons cover
paragraph/word spacing and hyphenation; restoration, source positions, inherited
defaults, reopening, dark palette and preview rollback remain intact.

An isolated physical Forma run also passes the retained fixture and installed
variable-axis checks with the new FW4 runtime. It uses its own onboard directory
and temporary runtime state; the installed Kobalt plugin checksum is preserved.
This is a runtime correctness check, not a firmware UI or performance acceptance
cohort.

Retained fixtures and wire rejection/frame-pool checks pass, as do quick native
tests, Qt 5.2 syntax, source guards and formatting. The SDK and Qt libraries are not
sanitizer-instrumented. Evidence is in `build/pag4/f2/hyphenation/` and
`build/pag4/f2/palette/`. Shared GUI editing is F3; fragmentation limits and
automatic image inversion are not resolved by these checks.

## F3 appearance preview foundation

The shared appearance editor can open a WebKit preview session backed by the
reader's existing BookClient and retained WebView. It borrows the publication
lease and font catalog, sends temporary requests with the owner's committed wire
generation, and leaves the authoritative source position and learned counts
unchanged. Rapid edits coalesce through the preview's own revision. Applying
uses the newest requested settings; canceling releases the facade and its queued
work. The owner retains renderer recovery and lifetime responsibility.

Editor and comparison requests have independent cancellation predicates and a
bounded queue behind the same retained view. Foreground reading requests take
priority. A renderer failure completes active and queued owners, so one failed
comparison cannot leave another editor waiting indefinitely. Actual-reader
checks cover overlapping foreground/editor changes, independent comparisons,
renderer failure and recovery on native, control, sanitized and packaged ARM
renderers.

The confirmed reader keeps its shared-memory frame. Durable editor pixels are
copied on the existing worker, releasing the second pool slot before another edit
renders. This preserves the two-slot producer pool. Shared appearance thumbnails
compose confirmed viewport placement and paper on the worker, and adjacent-page
thumbnails follow dark paper as well. Runtime resource metadata exposes the
already-known renderer PID; it is not saved in reading records.

Actual-reader checks pass for native pagination, the body-column control and the
packaged FW4 runtime under ARM emulation, including rapid edits, resize, cancel
during rendering, immediate reopening, apply during rendering and subsequent
navigation with the same renderer. ASan/UBSan checks, existing Blaze editor
regressions, quick native tests, Qt 5.2 syntax and source guards pass. Evidence is
in `build/pag4/f3/preview/`.

Text, Layout and Settings now use the shared interface, including presets,
restoring defaults, header/footer editing, Zen Settings and the engine selector.
The temporary WebKit font-size buttons are removed. Variable axes remain
available; synthetic thickness and unsupported publisher/normalization/layout
controls are hidden. Applying another setting or restoring defaults preserves
their saved fields, including absent and legacy values. Static-font presets
ignore unavailable axes instead of rejecting their supported choices.

WebKit preference writes queue on the profile writer and merge only their
changed fields. Word-spacing and paragraph-spacing comparisons render the
current publication through a temporary facade over the retained view. Their
cropping, scaling and comparisons run on the worker. They do not reuse Blaze
layout samples or persistent sample-cache entries from another passage.
Pagination's existing explanatory diagram stays a diagram. A native cover
remains the current passage in the editor rather than gaining a Blaze text
replacement. Temporary native frames omit annotation overlays because the
retained view has already rolled back; the committed frame restores them.

No dependency, rendering-policy, parser or saved-data format change is needed
for this GUI integration. Full firmware UI and performance acceptance remain
part of PAG4.4.

The shared UI workflow passes with the native SDK, body-column control,
ASan/UBSan and packaged FW4 renderer under ARM emulation. It covers native
comparisons, preset saving, header/footer changes, defaults, unsupported-field
preservation, engine selection and Zen dark mode. The F2 typography regressions,
Blaze appearance lifecycle, quick native suite, Qt 5.2 syntax, source guards and
formatting checks pass. Screen-review captures retain the unmodified Blaze
baseline and existing review history; user review is still pending.

## F4 nonlinear traversal

OPF admission retains a linearity flag beside every spine item. The full
admitted spine, URI authority and source-location paths are unchanged. A
per-request host traversal choice skips `linear="no"` items only when crossing
spine boundaries; intentional links, Chapters and source bookmarks bypass that
filter. Reopening a deliberately visited hidden section preserves the passage.
The current section remains readable after changing the setting.

Known filtered page totals omit nonlinear items. An intentionally visited
hidden item has no exact page index in that filtered total. Counts remain
reusable because the underlying per-spine layout is unchanged. An explicit
global choice reaches new openings and overrides stale book fields; without
that global key, a legacy book choice survives. Confirmed changes save through
the existing appearance writer, and the shared Styling checkbox is restored.
Inline asides and advanced DOM transformations remain separate work.

This is host traversal and metadata, with no SDK, wire, native layout-metric or
Blaze document-parser change. Existing appearance identity already includes the
setting, so no cache or saved-data format changes are needed.

Native, control, ASan/UBSan and packaged ARM checks pass for skipped first,
middle and last items, intentional note links, source bookmarks, temporary
preview policy, filtered totals, the shared Settings checkbox and reopening.
Admission/defaults models, F2/F3 regressions, Blaze appearance checks, quick
native tests, Qt 5.2 syntax and source guards pass. Evidence and the opened
Styling capture are in `build/pag4/f4/nonlinear/`. The following increments cover
user stylesheets and normalization. Native chapter-start alignment is still
fixed to a fresh spread.

### F4 — user stylesheets

The opening worker reads the existing `userstyle.css` path with the shared
256 KiB bound. Missing, empty, unreadable, oversized or NUL-containing files
leave the book readable without custom CSS. The admitted opening owns the bytes;
changing the file affects the next opening. Borrowed previews and later chapter
loads use the same WebView user stylesheet, without inserting source nodes or
changing the admitted resource set.

Wire version 10 adds opening-only CSS chunks and acknowledgments. Each chunk
fits the ordinary control-message budget; ordered offsets, a consistent bounded
total and completion before rendering are required. The host sends one chunk
per acknowledgment, without waiting on the GUI thread. The renderer installs
the completed CSS through the existing public WebKit user-content API before
the first load. No SDK rebuild or WebCore patch is needed. The native library,
source anchors and saved-data formats are unchanged; there is no persistent
native layout cache to invalidate for these opening-owned bytes.

Native, control, packaged ARM and ASan/UBSan reader checks pass with the maximum
accepted stylesheet, its appearance preview and reflow, chapter changes,
removal on reopening and unusable-file fallback. Ordered-transfer boundary and
malformed-packet checks pass, including under sanitizers. Existing native
typography and Blaze stylesheet regressions, quick native tests, Qt 5.2 syntax,
source guards and formatting pass. Evidence and the matching checksummed ARM
package are in `build/pag4/f4/user-style/`. No physical Forma UI acceptance is
claimed for this increment. Native normalization is covered below.

### F4 — native normalization

The shared Styling modal exposes native page-margin, bounded chapter-spacing,
text-color and light-weight rules individually. Its existing unsupported
opening-letter/paragraph transformations and combined presets stay hidden; saved
values survive native edits. The shared row summary describes customization
without promising a hidden preset picker.

Page margins are now conditional rather than unconditionally stripped. Turning
the rule off restores HTML/body publisher margins and padding inside the Layout
viewport. Chapter-spacing markers target an initial heading or forced page-break
block with positive spacing, skipping graphics, background images and negative
spacing. Color normalization shares the retained theme palette and keeps graphic
colors/paper. Native CSS light weights are raised to regular in ordinary text;
selected variable weights below their catalog regular value are raised only for
rendering. Saved axis values and protected content remain intact. Explicit
publisher variation axes are retained rather than guessing their regular value.

Styles and attribute markers preserve source paths. Wire version 11 adds a
validated normalization bit field to the 94-byte book request header. Color-only
changes retain layout identity and learned counts; spacing/weight changes reflow.
Rendering policy 31 requests repagination. Parsed content and saved-data schemas
are unchanged, and no user data is cleared. The existing WebKit SDK and dependency
patches are reused. Native chapter-start alignment remains a fresh spread for
each spine item; filling a spread across source documents is deferred because it
needs a different cross-document geometry contract for navigation and annotations.

Native, control, packaged ARM and ASan/UBSan reader checks pass for independent
rules, exact restoration when disabled, source anchors, preserved selected-axis
values, opening-illustration spacing, palette/count identity, dark-mode interaction,
the real Settings modal and persistence. Wire bit-field and layout/paint identity
checks pass, including under sanitizers. Native typography, shared standard/Zen
appearance controls, Blaze normalization, quick native tests, Qt 5.2 syntax,
source guards and formatting pass. Evidence and the matching ARM package are in
`build/pag4/f4/normalization/`. Review round 5 retains earlier feedback and adds
the opened modal and Styling entry point; no reviewer verdict is invented.
Physical Forma UI/performance acceptance remains part of PAG4.4.

### F5 — source progress and percentage destinations

Admission now exports an immutable spine-progress map into the native opening.
It uses admitted XHTML byte sizes, preserves spine occurrences and provides both
the full and nonlinear-filtered flows. It maps a validated within-spine source
fraction to an overall estimate and maps a requested overall fraction back to a
spine ordinal and local fraction. Results carry the byte estimate basis and
source generation, independently of layout. Invalid inputs, empty filtered flows
and arithmetic overflow remain unavailable.

Building the map reads metadata only. Within-spine measurement and destination
resolution belong to the renderer's DOM, avoiding another host-side XHTML parse
and assumptions about agreement between XML and browser DOMs. The renderer now
measures counted Unicode codepoints and atomic graphics in its actual DOM. Its
bounded index survives appearance reflows, uses checkpoints for long text nodes
and is released when the document leaves. Script and style contents do not count;
source units remain independent of CSS visibility and pagination.

The reader-session percentage API selects the admitted spine occurrence and
resolves the local fraction through that index into native range geometry. It
reuses the retained view. Invalid fractions are rejected, interrupted requests
continue after reflow, and an unresolvable or hidden target preserves the current
frame and reports failure. Returned source progress is a separate byte-based
estimate, never a page count or an exact pagination result. Wire version 12 adds
validated percentage destinations and optional source extents; matching host and
renderer binaries are required. Parsed content, saved data and SDK inputs remain
unchanged.

The shared reading menu and Percent of book header/footer field now prefer source
progress, with an estimate mark even after page totals become available. Source
percentages do not hide known chapter/page fields or change their units. Navigate
uses its existing position rail as an explicit 0% to 100% control; release commits
the jump and refreshes the retained previews. Chapter arrows, adjacent previews
and Return to passage keep their existing behavior. A compact centered percentage
keeps the endpoint labels distinct on phone layouts.

Native, control, packaged ARM and ASan/UBSan reader checks cover filtered spine
navigation, reflow interruption, long Unicode paragraphs, graphic-only content
and failure recovery. Wire and Unicode checks also pass under sanitizers. Quick
native tests, Qt 5.2 syntax, source guards and formatting pass. Evidence and the
matching ARM package are in `build/pag4/f5/native-source/`. The Forma availability
check was read-only; physical reader acceptance is still pending. Headless UI
checks cover percentage jumps and exact return to the opening image across the
gallery's declared sizes and themes, plus control and packaged ARM renderers.
Header/footer model checks retain estimate marks and decimal precision alongside
page counts. Source navigation, header/footer formatting and the existing standard
and Zen appearance flows also pass under ASan/UBSan. UI
evidence is in `build/pag4/f5/progress-ui/`; review round 7 retains earlier
appearance captures alongside the new menu and Navigate views. No reviewer
verdict is invented.

### F5 — page-count confidence

Observed viewport extents now produce estimated chapter totals and whole-book
prefixes/totals. Visiting every spine item does not promote those observations to
exact reading pagination. Positioned overflow, readable nested columns,
intentional blanks and spread padding still need native fragment evidence.
Source progress remains separate and does not change its basis when counts are
learned. Exact page-number navigation stays unavailable with unverified counts.

Shared chapter totals, remaining-page counts and count-derived percentages honor
their estimate flags. APIs that return a bare whole-book page number without a
confidence field leave it unknown; bookmarks and Return to passage retain their
source targets and chapter labels. The standalone WebKit session check uses the
supported appearance/preview APIs and current typography rather than the older
probe's retired limits. No layout algorithm, SDK, saved-data format or persistent
cache changes are involved.

The persistence investigation found that `Appearance::sameLayout` and the
viewport are sufficient only within the current source/runtime lifetime. A disk
key also needs the publication fingerprint, native runtime and applied patches,
content identities of the actual font and hyphenation resources, effective
styles, user CSS and spread geometry. Temporary Fontconfig paths and file times
are not content identities. No persistent count cache is enabled without this
complete identity and explicit confidence.

Background full counting remains disabled. In the pinned GLib bridge,
`webkitWebViewRunJavaScriptWithParams` checks cancellation when the script reply
arrives; it does not forward cancellation as an interrupt for synchronous script
or layout work. Borrowing the sole view for another spine would require restoring
the reading document before the next turn. A count-only request would avoid the
snapshot but still incur that load/layout work. Source progress therefore opens
without waiting for counting; a background implementation needs demonstrated
foreground cancellation and restoration bounds before it can be enabled.

The full standalone reader contract passes with native, control and ASan/UBSan
renderers, including cross-engine source checkpoints and count invalidation.
Estimate formatting, quick native tests, Qt 5.2 syntax, guards and formatting
pass. Targeted native and packaged ARM UI checks retain percentage navigation
and source-based return actions. Evidence is in `build/pag4/f5/count-confidence/`.
Review round 8 adds the updated return caption and keeps the earlier appearance
contexts and original baseline. Physical Forma acceptance is still pending.

### F5 — publisher navigation metadata

Native openings now carry the admitted navigation document's page list and
landmarks into the shared Chapters controls. NCX-only books also expose their
page list, using the publisher label or its page-target value. Numeric labels
use the existing keypad; other labels and landmarks use the existing lists.
The worker reads the bounded navigation member once and parses each list with
the same XML, nesting and entry limits as Chapters. Only valid, query-free
targets within admitted spine members are retained. Each list is independent,
so a malformed optional tail does not discard a completed table of contents.

Navigation destinations use admitted metadata directly. Current printed labels
also use the native source-marker query described below. Manual main-text
boundaries and explicit publication defaults use the same source index, as
described below.
No SDK, layout algorithm or saved-data format changes are
needed for these controls.

Bounded parser regressions and the full native reader session pass under
ASan/UBSan. Quick native tests, Qt 5.2 syntax and source guards pass. Headless
interaction checks cover the declared screen and theme variants, with control
and packaged ARM checks on the phone and six-inch layouts. Phone landscape
uses the existing modal pager to reach Other page labels. Direct comparisons
retain the original keypad and list typography, spacing and dividers. Review
round 9 adds these controls while preserving earlier contexts and original
checksums. Evidence is in `build/pag4/f5/publisher-navigation/`; physical Forma
acceptance and the user's review remain pending.

### F5 — native source-marker queries

The retained renderer can now resolve a bounded batch of publisher fragment IDs
to source locations and counted source extents in its displayed DOM. Empty IDs
name the body. Empty or hidden pagebreak markers retain their source order;
missing IDs and targets outside the body remain unavailable in their result
slots. The query uses the existing bounded source index without layout work,
navigation or a second view. It does not parse XHTML on the host.

Wire version 13 adds these queries and their validated replies. Batches are
limited to 16 IDs of at most 512 UTF-8 bytes each, with bounded source paths and
extents. Host replies belong to the displayed revision; foreground reflow
discards a superseded query. This is the source-resolution foundation for
current publisher labels and main-text boundaries. The current-label consumer is
described below, followed by manual main-text ranges and publication defaults.
Saved source
locations, SDK inputs and pagination are unchanged.

Focused host checks pass with native, control, packaged ARM and ASan/UBSan
renderers. They cover hidden and Unicode markers, missing and outside-body IDs,
reflow stability, unchanged displayed pixels and foreground supersession.
Wire bounds and Unicode location checks also pass under sanitizers. The fresh
ARM package and logs are in `build/pag4/f5/source-markers/`. The existing
compositor probe was left intact rather than reviving its older API assumptions.

### F5 — source table-of-contents selection

The opening worker indexes admitted ToC destinations by spine item. Body targets
are available without layout; fragment targets resolve in batches through the
displayed native source index. Printed labels, fragment boundaries and ToC
selection share the bounded scalar source-result cache. Each feature retains
its required derived proofs for its source lifetime, so general cache eviction
does not undo known chapter positions. ToC proofs are bounded by the existing
publication entry limit; no additional WebView or whole-book scan is involved.
Manual ToC boundaries reuse those proofs after general-cache eviction. A boundary
learned before ToC batches complete also populates the matching admitted rows,
so cancelling the remaining batches cannot discard the manual boundary.

The manual-boundary eviction regression was reproduced before this reuse. It
passes with native, control, packaged ARM and ASan/UBSan renderers, alongside the
full-session contracts, Qt 5.2 syntax, source guards and quick native checks.
Evidence is in `build/pag4/f5/chapter-boundary-proofs/`.

Selection follows the nearest preceding source target, retaining the last row
at equal positions as Blaze does. Missing and outside-body IDs are ignored;
unknown intervening fragments prevent speculative current/next selections.
Reflow does not change learned source positions. Foreground renders cancel
pending marker batches, and appearance previews retain the confirmed passage's
selection. The shared session publishes the selected title and row separately
from its existing estimated spine page counts; this does not establish ToC
chapter pagination or graph measurements. Source progress ticks are described
below.

Native, control, packaged FW4 ARM and ASan/UBSan source-session checks cover
nested entries, equal destinations, missing/foreign targets, cache eviction,
reflow, foreground cancellation and preview ownership. Evidence is in
`build/pag4/f5/source-chapters/`. The renderer, wire protocol and saved-data
formats are unchanged. Full-session contracts, quick native tests, Qt 5.2 syntax
and source guards pass. Native, control and packaged ARM publisher-navigation
interaction checks pass on phone and six-inch layouts. Their native captures
match the prior review checksums, so round 12 remains applicable. Physical
acceptance remains pending.

### F5 — source progress ticks

The shared progress bar now uses the retained ToC source proofs on the same
byte-weighted scale as its source progress. Main-text boundaries and the selected
non-linear flow project both the bar and its ticks together. Starts at either
end are omitted; equal ticks are deduplicated and sorted. The existing depth
selection and width-based density limit remain in force.

Body targets can supply ticks before layout. Fragment targets require their
native source proof. A depth whose unresolved targets could change the chosen
set remains deferred, while a fully proved useful shallow depth does not wait
for unnecessary nested fragments. Targets outside the main-text range cannot
delay it. No partial level is displayed, no page total is inferred and no extra
query, WebView, persistent cache or saved field is introduced for ticks.

The source-session checks cover pending targets, scoped ranges, depth selection,
non-linear projection, density, reflow and general-query eviction. The shared
window check verifies the chapter break before and after percentage navigation.
Evidence and before/after captures are in `build/pag4/f5/source-ticks/`.
Native, control, packaged FW4 ARM and ASan/UBSan source checks pass, as do the
full-session contracts, quick native suite, Qt 5.2 syntax and source guards.
Progress-window checks pass across the declared variants, with paired control
and ARM checks on phone and six-inch layouts. Direct before/after comparisons
retain the surrounding typography, alignment and spacing. Review round 13
preserves the originals and earlier contexts; its verdict remains with the user.

### F5 — source chapter percentages

The Chapter Percent header/footer field now uses the selected ToC entry's source
range rather than the measured spine item's page fraction. Its start and next
entry reuse the retained native proofs. An unresolved next target leaves the
field blank; a proved final entry ends after the final listed spine item,
excluding an unlisted trailing file. The selected non-linear flow projects
the current passage and both boundaries together. Main-text choices do not
redefine the chapter's ToC range.

The shared session carries a separate byte-based estimated query, preserving
its confidence and the confirmed passage during appearance previews. The field
uses the existing whole/decimal formatting and `~` marker. Pending source scope
does not fall back to spine-page percentage, and its confidence is independent
of the separate page fields. No additional native query, WebView or saved field
is required.

The focused session checks cover nested scope, deferred endpoints, trailing
content, non-linear projection and preview ownership. Public header/footer
checks cover pending and estimated source values alongside separate page fields.
The existing progress-window fixture selects Chapter Percent in a custom header
and checks its value before and after percentage navigation. Before/after
captures and evidence are in `build/pag4/f5/source-chapter-progress/`.
Native, control, packaged FW4 ARM and ASan/UBSan source-session checks pass.
Formatting checks pass normally and under sanitizers; the full-session contracts,
quick native suite, Qt 5.2 syntax and source guards also pass. Progress-window
interaction checks cover the declared variants and paired control/ARM layouts.
The before-capture keeps the existing field configuration and surrounding page;
round 14 records that behavior and round 15 shows the source percentage. The
original feature baseline and earlier contexts remain intact. Physical acceptance
and the user's review remain pending.

### F5 — chapter page scope

Measured spine extents no longer supply page fields for a different ToC range.
A complete body-to-body chapter in adjacent spine items, or a proved final body
chapter, can use the displayed spine's estimated counts. Internal fragment
chapters, multi-file ranges, unresolved endpoints and unlisted trailing files
leave chapter page values unavailable. A fragment at source offset zero alone
does not prove the absence of leading blank pages.

The shared chapter getters enforce that scope for Header/Footer and Stats.
Chapter with page retains its title when no count is available; page-only
fields stay blank without a permanent Calculating message. Source chapter
percentage remains independent. Internal PageInfo and the SpineItem-tagged
counter retain the observed extents for navigation and diagnostics. Appearance
previews keep the confirmed scope proof while rendering their own local counts.

Focused native session checks cover nested and multi-spine chapters, unlisted
trailing content, preservation of raw spine counters and a complete final body
chapter. Formatting checks cover unavailable counts with available source
percentages. Evidence is in `build/pag4/f5/chapter-page-scope/`. No renderer,
wire, cache or saved-data change is involved.
Native, control, packaged ARM and ASan/UBSan source-session checks pass, with
full-session contracts, sanitizer formatting checks, Qt 5.2 syntax, source guards
and quick native validation. Paired phone/six-inch interaction checks retain the
available body-chapter page fields; their native capture checksums match round
15. The absence of unscoped fields is covered by the session and formatting
regressions. Physical acceptance remains pending.

### F5 — non-adjacent local previews

The session's page-preview API can now request any observed local page in the
current WebKit spine layout. It reuses the adjacent preview path for renderer
requests, revision checks, cancellation, bookmark indication and worker-side
thumbnail scaling. The confirmed page retains its fast scaling path. No extra
WebView, renderer query type, image cache or background layout is introduced.

These local indexes remain distinct from verified whole-book page numbers;
the change does not enable arbitrary global page navigation from estimated
counts. Foreground turns cancel previews through the existing serial and queue
ownership. Focused native session checks compare distant and reverse thumbnails
with the pages reached by ordinary turns, preserve source/frame metadata, and
reject a preview superseded by a foreground turn. Existing adjacent and
cross-spine preview contracts exercise the shared path. Evidence is in
`build/pag4/f5/local-previews/`.
Native, control, packaged ARM and ASan/UBSan source-session checks pass, with
full-session preview contracts, Qt 5.2 syntax, source guards and quick native
validation. Paired phone/six-inch Navigate interaction checks pass; native
captures retain round 15's checksums. A read-only Forma inventory confirms the
original installation and an idle reader; the current paired application still
needs physical validation.

### F5 — current publisher labels

The existing publisher-numbering preference now applies to WebKit and appears
in its shared System settings. Turning it on or off updates numbering without
rendering the page. Opening indexes page-list metadata on the worker. The host
resolves current-document markers in bounded asynchronous batches and caches
their extents for recently viewed spine documents. Labels follow resolved DOM
source order, even when the metadata entries are shuffled; missing markers do
not become guessed positions. The cache belongs to the admitted source lifetime
and survives appearance reflow without a disk format or SDK change.

The reading menu, header/footer and newly captured return passages use the
current label when available. A new frame clears the old label before resolving
its replacement; callbacks check the source lease, revision, request and current
preference. Pending foreground turns take priority. Current labels do not wait
for whole-book pagination and do not promote estimated counts. Unresolved labels
use the shared screen-number fallback. Historical source positions use the
consumers described below, including continuation from resolved earlier spine
documents.

Current-label and setting interactions pass across the declared screen/theme
variants, with control and packaged ARM checks on phone and six-inch layouts.
Focused real-session checks pass normally, under ASan/UBSan and with control and
packaged ARM renderers, including toggling without rendering, reflow and shutdown.
The full standalone session contract also passes normally and under sanitizers.
Quick native tests, Qt 5.2 syntax, source guards and formatting pass. Direct System
screen comparisons retain the original typography, alignment, spacing and
dividers. Review round 10 keeps the earlier contexts and correct System page
identities; evidence is in `build/pag4/f5/current-labels/`. User review and physical
Forma acceptance remain pending.

### F5 — manual source main-text ranges

The shared Chapters menu now offers native Mark as start, Mark as end and
restore actions when their source boundaries can be resolved. An end includes
the selected entry's descendants and unlisted split-spine content before the
next chapter, following the shared reader contract. The final listed entry ends
after its last included spine file, matching Blaze even when an unlisted section
follows. Body boundaries use admitted spine metadata; fragments use the actual
native DOM and a bounded source-lifetime
cache. Unloaded fragments remain deferred without borrowing the reading view.
URI and href indices are prepared on the opening worker so a large table of
contents does not multiply linear spine searches on the main thread.

Resolved main-text progress is a byte-based source estimate, separate from
whole-volume source progress and from pagination. Marking or restoring a range
does not render the page. Progress strips can update independently of page
pixels. Navigate's percentage rail retains the whole-volume scale, so it can
reach material outside the range. Until an unloaded saved fragment resolves,
the whole-volume source estimate remains available. Main-text page offsets and
totals stay unknown; source ranges never promote viewport counts to exact pages.

New manual choices use the existing index/title/position fields without a
Blaze-specific anchor. Blaze can resolve that supported fallback on reopening;
WebKit preserves inherited Blaze anchors until the corresponding choice changes.
Crossed choices are repaired against the full source flow, independently of
non-linear filtering. Setting a first start retains a fitting end, while moving
an existing start forward restores the default end. Saved format and cache
versions remain unchanged. The asynchronous checkpoint writer saves changed or
cleared choices even without a reading move, preserving the latest supported
record. Close-and-reopen checks exercise both paths in the shared reader window.
Explicit publication defaults are described below. Inline semantic and narrative
boundary inference remain unavailable; manual and publication-declared ranges
cover this milestone's boundary controls. Completion and finish-book workflows
belong to F6 reading activity.

Qt 5 syntax, source guards, quick native checks and the shared book-checkpoint
tests pass. Native navigation captures cover the supported display variants;
representative control and FW4 ARM runs pass the same save/reset workflow.
Source-range and full-session checks pass normally and under ASan/UBSan, as does
the shared-window close-and-reopen regression. The SDK libraries remain
uninstrumented. Review round 12 preserves the original baseline and prior
contexts; no user review verdict is inferred. Physical Forma acceptance remains
separate and pending.

The final-listed-chapter case was reproduced under the previous native rule
and corrected to match Blaze's existing boundary. The ordinary mark-and-navigate
regression passes with native, control, FW4 ARM and instrumented native renderers,
alongside full-session and quick native checks. Evidence is in
`build/pag4/f5/trailing-boundary/`.

### F5: explicit publication main-text defaults

The existing package and navigation parser supplies EPUB 3 landmark and EPUB 2
guide hints on the opening worker. Native defaults recognize `bodymatter`,
`backmatter`, `appendix`, `index`, `bibliography` and `glossary` landmark semantics;
the legacy guide recognizes `text`, `bibliography`, `glossary` and `index`.
Only admitted spine targets qualify. Unlabeled anchors can still supply hints;
namespaced semantics and URL checks remain strict. An excessive hint group is
ignored rather than used partially. No spine-content parser or extra WebView
is introduced.

Source order selects the earliest usable start and the earliest excluded
passage after it, independently of NAV order. A front-matter index cannot become
the end of a later body. Body targets resolve from admission metadata; fragment
targets use the native DOM. Confirmed-unavailable targets are distinct from
pending queries and share the bounded source-query cache. Invalid IDs are ignored.
The admitted default hints retain their own bounded scalar proofs while other
documents remain deferred; unrelated source-query eviction cannot undo a visit.
Spine interval bounds prove when an unloaded hint cannot displace an already
resolved boundary, so irrelevant later documents do not delay the range.

Relevant unloaded fragments remain deferred, retaining whole-volume source
progress in the meantime. Two explicit manual sides can reopen without waiting
for those defaults. A reset or a changed start that restores the default end
must still produce a valid range, following Blaze's existing action contract.
An explicit manual end of book stays distinct from an absent manual end.
Resolved default bounds are cached as source fractions and projected through
the selected non-linear flow without changing the stable byte weights.

Defaults remain disposable metadata, not manual choices or saved fields. The
record format, renderer bundle and wire version remain unchanged. Cached DOM
content and pagination geometry are unchanged, so no parsed-document or rendering
cache policy is invalidated. Inline EPUB semantics and narrative inference are
still separate work; this is explicit metadata support rather than complete
automatic-boundary parity with Blaze.

Public metadata checks pass normally and under ASan/UBSan. Native, control,
packaged FW4 ARM and instrumented source-session checks cover both EPUB versions,
manual/reset interactions and deferred hints. The confirmed-invalid-target case
was reproduced before the query-state refinement. Full-session contracts, Qt 5
syntax, source guards, formatting and quick native checks pass. Shared-window
numbering and range persistence also pass; their captures retain the prior
checksums, so review round 12 remains applicable. The prior UI sanitizer result
is reused for unchanged controls; SDK libraries remain uninstrumented. Evidence
is in `build/pag4/f5/default-ranges/`. Physical acceptance remains pending.
An eviction regression fails before retaining partial default proofs and passes
with native, control, packaged FW4 ARM and instrumented renderers; its evidence
is in `build/pag4/f5/default-proof-cache/`.

### F5 — canonical source boundaries

The native boundary query also accepts canonical element paths and counted text
offsets. It resolves them through the same source-unit index as fragment IDs,
without geometry queries, navigation or another WebView. Nested inline content
and source offsets retain their positions after reflow. Missing elements and
out-of-range text offsets do not invent a boundary. Foreign unloaded documents
still defer to a later visit or a source-lifetime cached result.

The bounded request shares the marker reply parser and asynchronous completion
path. A foreground render supersedes pending results before they can enter the
boundary cache. Host and renderer use wire version 14 together; the prepared
WebKit libraries, parsed-content policy, layout policy and saved-data formats
are unchanged. Historical publisher labels use the consumer described below;
source-based chapter selection remains a separate consumer.

Protocol bounds and truncation checks, native/control/FW4 ARM source contracts,
the full native session contract, Qt 5 syntax, source guards and quick native
checks pass. Instrumented protocol and focused session checks pass under
ASan/UBSan. Existing shared-window publisher navigation and range persistence
also pass with the paired native frontend. This backend-only increment reuses
the prior UI sanitizer result; a redundant UI rebuild was stopped after the
focused targets completed. No new UI captures or review verdicts are needed.

### F5 — historical publisher labels

Turning publisher numbering on can now resolve existing return-history and
search-origin labels from their canonical source positions. The requested
position determines the label, independently of the displayed page and viewport
counts. Current-document positions resolve through the native source index;
previously resolved positions can use the source-lifetime boundary and marker
caches after another spine document opens. An incomplete foreign document stays
unresolved, preserving the existing fallback rather than querying the wrong DOM.

The batch removes duplicate positions, processes one source query at a time and
yields between entries, including cache hits. Lease and frame checks prevent a
superseded batch from updating the reader. Raw source extents share the existing
bounded boundary cache; labels reuse the existing document-marker cache.
Resolving history does not render or navigate, and requires no new wire, SDK,
saved-data or cache-policy version. Cross-spine continuation follows the proof
requirements described below.

Requested-position and cached-foreign-position checks pass with native, control,
FW4 ARM and instrumented native renderers. The full standalone session contract
passes normally and under ASan/UBSan. Quick native checks, Qt 5 syntax, source
guards and the existing shared-window numbering and range-persistence checks
pass. The UI geometry and review round 12 remain unchanged; the prior UI
sanitizer result applies to those unchanged controls. Evidence is in
`build/pag4/f5/historical-labels/`.

### F5 — publisher labels across spine documents

A resolved print label continues into later spine documents without markers,
and before the first marker in a later document. Continuation uses the nearest
earlier metadata-bearing document only after its native markers have resolved.
An unloaded or incomplete intervening page list blocks an older cached label.
A document whose markers are all confirmed missing can be skipped. Missing
cache evidence keeps the existing fallback; the query never opens another view.

The opening worker prepares ordered marker-document indices alongside the URI
indices. A page turn uses a binary lookup and the existing bounded marker cache,
without rescanning the spine. The existing completed-marker scan retains each
document's final resolved label. Current and historical label lookups share
these rules. The renderer bundle, saved formats and cache policy are unchanged.

Native, control, FW4 ARM and sanitizer checks pass for continuation and its
deferred cases, including the production session's accepted label. The full
session contract passes normally and under ASan/UBSan. Qt 5 syntax, source
guards, formatting and quick native checks pass. Existing shared control and
UI sanitizer results remain applicable; this increment changes source-label
data, with no control or layout edits. Evidence is in
`build/pag4/f5/continuing-labels/`.

### F5 — Forma first-boundary edit correction

The physical Forma reproduced an abort when choosing **Mark as start** with an
empty saved boundary object. A focused ARM Qt 5.2 reproducer failed when editing
the shared empty nested object and passed when an empty edit began with a fresh
`QJsonObject`. `qt::editableObject` applies that correction to both WebKit and
Blaze chapter-boundary actions. Populated objects retain ordinary copy-on-write
behavior. The Pewter regression covers the first edit and reset without changing
the original object. Saved-data and cache formats are unchanged.

The corrected Qt5 evaluation package was deployed to the existing isolated
Forma test installation on 6 December 2026. The loaded reader module matched
SHA-256 `fd6fc00c2b780ce9abfb3e05b764d27e31a2b8e40fdb4540a759f36b1262a387`.
The original RV0b image fixture accepted Chapter 2 as its start without a crash,
displayed the start flag, and accepted subsequent page turns in the same process.
Normal close saved the boundary; inspection used only a copy of the closed
profile. Following a device restart, a fresh corrected reader process reopened
the same fixture with its Chapter 2 start flag intact. No new crash report was
created. This verifies this action and persistence on the Forma, not full F5 or
PAG4.4 device acceptance.

The normal source-session and instrumented source/full-session regressions pass,
as does the full Qt5 SDK compile/link and Pewter compatibility suite.
Prepared Qt and WebKit libraries remain uninstrumented. The original installation,
Nickel database and configuration hashes match their preflight values after
restoration; the normal watchdog is running, with no test mounts or renderer
helpers left active. The isolated corrected package and evidence are retained.
Evidence is in `build/pag4/f5/forma-fixed-validation/`, including screenshots,
closed-profile boundary data, module identity and restoration checks.

### F5 — source chapter graph and book map

The shared Stats chart now uses resolved source chapter lengths when WebKit has
sufficient navigation evidence. The map retains ToC row identity, orders lengths
by resolved source position and assigns a duplicated boundary's interval to its
last row. An unsupported destination is omitted; an unresolved relevant fragment
defers the complete graph. Excluded non-linear sections neither contribute length
nor delay it. The final listed range keeps its exclusive spine boundary, so an
unlisted trailing section does not enlarge its last chapter.

Chart weights are relative source estimates, not word totals or page counts.
Chapter/book percentages retain the existing estimate mark; unavailable figures
remain blank. The book-map overview reuses the shared rail, brackets, typography
and disclosure. It shows the current source chapter and chapter boundaries on the
whole-volume scale. Gesture movement stays local to the overview; release makes
one source-percentage request, while cancellation retains the reading passage.
Page-based zoom controls remain hidden for this map.

The source model, shared-reader navigation and publisher-boundary checks pass.
Representative control and packaged FW4 ARM runs pass the same map and graph
workflow. Shared Blaze navigation/graph checks pass without a WebKit override.
The Qt5 syntax check, source guards, quick native suite and instrumented source
model/UI checks pass. The refreshed Qt5 package was also exercised on the Forma:
the source chart opened, its estimated percentages were visible, and releasing
the whole-book map moved from Chapter 2 to Chapter 3 with new previews while
Nickel retained PID 2821. The loaded module was verified as
`5dedbcaa19930a6f02809eabbf18edf60ae39644c0d3600d8b78b17bf71ee680`.
After closing, the original plugin, backend, native database and configuration
hashes passed restoration checks. A final accessibility-label correction was
checked on desktop after that package run. The SDK/runtime and wire protocol are unchanged;
no new renderer, publication parser or saved-data format is introduced.

Before-captures use the unmodified UI executable. The separate baseline-builder
attempts lacked a recorded dependency mount, then a runtime library, and remain
excluded evidence. The passing before-captures have verified gallery checksums;
the complete earlier Original baseline and previous review rounds are preserved.
A broader test-driver attempt incorrectly supplied the WebKit override to a
Blaze-only book scenario; the corrected engine-specific checks are recorded
separately. Evidence is in `build/pag4/f5/source-map-*` and
`build/pag4/f5/forma-fixed-validation/`.

### F5 — pagination cache and background-count investigation

`BookClient::accept` retains per-spine page observations for the confirmed
appearance and content viewport. Changing either clears those observations;
publication resources, font catalog and user stylesheet are immutable for that
opening. Even after every spine has been observed, the total remains
`ReadyEstimated`. Visiting every document cannot establish that scroll extent
contains only readable pages. PAG3's positioned/nested overflow, intentional
blank-page, alignment-padding, nested restoration and table-reflow cohorts remain
the relevant correctness evidence. Their known failures are not promoted into
exact page navigation by this milestone.

Persisting these observations was evaluated by reading the current ownership
and invalidation paths. A reusable key must include the publication fingerprint,
the renderer/runtime and applied patches, body and content viewport, spread and
gap, complete effective appearance, actual font files/axes, hyphenation resources
and stylesheet bytes. A process-local layout generation is not that identity.
The current bundle identity is useful provenance but does not identify the
firmware font resources used by an individual opening. Persisting counts without
those identities would reuse stale estimates after resource changes. The
in-memory observations therefore remain the current cache; persistent pagination
is deferred rather than written to saved book state with an incomplete key.

Background counting was evaluated against the retained-view lifecycle. The
single view also supplies the displayed DOM, range geometry and previews.
Navigating it through unvisited spine documents would displace those resources
and make foreground input wait for restoration. A separate view adds the memory
and shared-process contention already measured in RV0/RV0b, and still does not
make counts authoritative. No idle timer, extra WebView or whole-book layout gate
is added. Immediate source navigation stays independent of that work. A future
counter needs a measured foreground-priority cancellation protocol and the
complete cache identity above before production adoption.

This investigation is based on current code and the existing recorded pagination
and view-memory cohorts; it does not claim new hardware performance measurements.

### F6 — local activity and completion increment

WebKit now uses the shared active reading clock and local history owner. Source
positions identify interval endpoints. Sleep freezes the clock; resume and the
existing session timeout retain their normal semantics. Source-based completion
uses resolved main-text progress and the final linear page, with the shared
finish choice and prompt suppression saved locally.

Activity checkpoints read the latest supported book record on the profile worker,
merge only supported WebKit fields and commit the history snapshot in the same
transaction. The shared activity writer provides bounded retries, failure
cooldown and asynchronous close ordering. Other-engine positions, unknown source
companions and unrelated supported fields retain their existing preservation
rules. No database or book-record version changes. Native Kobo observation,
estimates, minute work and recent-book updates remain outside this increment.

Native session checks cover active time across sleep, failed-transaction rollback,
retry and a close during a pending save. The shared Blaze reading-book checks
also pass. Instrumented and refreshed Qt5 package validation are recorded with
this increment's evidence. The source-statistics work below extends this activity
increment.

### F6 — incremental source statistics

Source word counting reuses `PageEstimateMeasurer` and its logical word counter
on the existing publication worker. Each parser step consumes at most 8 KiB.
The initial resource-cache fetch can read the admitted member as a whole, so
advisory counting is limited to 512 KiB per spine item. A larger item keeps its
counts unavailable without changing normal renderer access. The current spine
is prioritized; subsequent items advance only when foreground rendering, queries
and resource work are clear. Counting yields to new worker requests and pauses
with the session. Closing drains the accepted worker step before releasing the
publication. No extra WebView or whole-book opening gate is introduced.

Per-spine word measurements are projected through the existing source ranges.
The projection estimates within-spine word density; it does not replace the
stable byte-based reading percentage. CSS can hide source text, so word totals,
chapter lengths and remaining-word figures retain estimated confidence. A missing
count or unresolved range leaves the affected statistic unavailable. The chart
can remain deferred while an available whole-book statistic is shown.

The shared local pace accepts a sample only for a confirmed forward source turn
with the same opening/layout generation and non-linear filter. It uses the
change in estimated source words over active reading time, without synthetic
page numbers. Jumps, reflows, backward movement, rapid turns and pauses retain
the normal sample filtering. Deferred source metadata does not consume the
previous page's sample. Source samples use the existing bounded word/time pace
record and are included in the shared activity transaction. Header/footer time
fields and Stats retain estimate presentation after learning.

The focused source-count and pace models and complete native reader session pass.
The native UI checks, instrumented source/session models and packaged FW4 ARM
source checks pass. The quick native suite passes after its Git-based build
fixtures are rerun in the prepared SDK and the partial-statistics check is
registered with its owning QtTest class. The earlier runtime image lacked Git;
those setup failures remain separate from accepted results. Evidence is retained
with the F6 source-word runs under
`build/pag4/f5/forma-fixed-validation/`; no package/runtime or wire change is
required. No source word count cache is persisted and no saved-data version is
changed.

The final Forma module was verified as
`78d49793b88c6a560f3fa9b784f7bcf3e8bf8d2193c0f3b6e81b4b670e495847`.
In Nickel PID 6663, the fixture showed estimated chapter/main-text word totals
and remaining time, an advancing session clock and a delivered hardware turn.
Clearing the manual start and choosing **Mark as start** again preserved the
process and recreated the Chapter 2 flag without a new crash report. Navigation
to the final spine opened the shared finish choice. Choosing **Mark as finished**
closed normally. A copy taken after the test process stopped passed SQLite
integrity and retained a completed 511,522 ms interval, the source finish position
and the Chapter 2 start. The original plugin, backend, native database and
configuration hashes passed restoration checks. Normal Nickel and sickel resumed.
The later housekeeping connection found the device unreachable; restoration was
already confirmed by the successful hashes and normal process IDs above.
An earlier hardware attempt expired through the restoration guard while the chat
was inactive; its interrupted interval is excluded from this completion evidence.

The source Stats screenshots were compared with the existing shared Stats screen:
caption/value alignment, fonts, word row, dividers and cells retain the same
metrics. Source word figures have one estimate mark; time uses the existing
estimated-duration presentation and preserves the time-rounding preference.
Review round 17 retains the previous Original baseline and review history. The
new screens are queued for later user review; no user verdict is inferred.

### F7 — reader interactions

The shared dictionary, nested-definition history and My Words remain the owners
of lookup presentation, preferences and persistence. WebKit source extraction
now returns bounded surrounding sentences, omitting explicitly hidden source text
and script/style content. CSS visibility is not inferred by this source index. Inline
word lookup joins ordinary markup within an 8 KiB, 512-node window and keeps
individual Han character lookup. Saved book lookups retain fingerprint-bound
source endpoints; definition-only nested words do not invent book positions.
Dictionary choices are saved on the shared profile writer without blocking input.
Each write merges the latest record, preserving reading position and unfamiliar
fields. Failed writes restore the accepted choice, and queued choices retain
their order. The choice survives closing and reopening the book.

Page-edge tokens are resolved on the publication worker and combined with the
existing committed-view geometry queries. Shared handles continue across pages
and adjacent spine sections; releasing a completed continuation reopens the
annotation actions. Source excerpt extraction is limited to 8,192 UTF-16 units
and at most 16 intervening spine boundaries. Cross-section geometry clips to the
current document, without displaying handles for endpoints outside its viewport.
Overlap checking indexes each relevant section once and leaves unresolved legacy
ranges unchanged. Editing, recolouring, notes and deletion use HighlightSession.

Footnote previews keep basic paragraphs, emphasis, lists and blockquotes in the
existing popup. Only supported markup is copied; resource loading and source
navigation keep their existing admission rules. Link return history and search
continue through the shared controls.

Visible admitted image resources are included in the confirmed frame metadata.
The shared image viewer extracts the resource on the existing publication worker,
uses the shared decoder and retains zoom and pan under a stable source-image
identity. No extra WebView is created. The metadata lives alongside the leased
page image, preserving the read-only buffer and its ownership. The frame carries
at most 24 image regions. Inline drawings without an extractable admitted raster
resource remain outside image inspection.

Legacy Blaze anchor translation was investigated separately. The existing
`EngineDocument::locationOf` needs a matching Blaze document to interpret its
XPointer and remove generated wrappers. A legacy endpoint string alone is not a
WebKit child-index path. F7 retains unresolved entries and does not reinterpret
or rewrite them. The F8 worker bridge below adds matching-document conversion
while retaining unresolved entries.

The host and renderer now pair at wire version 15 for image regions and the
explicit writing-axis flag on range geometry. No WebKit library patch, parsed
content change, persistent cache or saved-data version change is required.
Checkpoint reports were also corrected to describe the current WebKit frame;
durable book/activity writes still merge source deltas on the worker.
Validation evidence is retained under `build/pag4/f7/`. The quick native suite
passes. Targeted checks cover dictionary context and nested
history, saved source positions, choice persistence and failed-write recovery,
same-section and adjacent-section handle continuation, source geometry after
reflow, and shared image viewing on reader and phone layouts. The reader-session
model and the dictionary, continuation and image UI checks also pass with
address and undefined-behaviour instrumentation. The
paired ARM renderer passes the source-geometry checks, and the Qt 5 host package
passes compile, link and package validation.

The image viewer's fit and zoom captures match the shared Blaze viewer pixel for
pixel on both layouts; entry captures retain the engines' existing cover and
return-label differences. Screen-review round 18 preserves the Original baseline
and earlier review history. Its new image screens await human review. Physical
F7 UI and performance acceptance have not run: the Forma retains the installed
F6 package requested for manual testing.

### F8 — engine interoperability and synchronization

The shared position bridge now restores legacy-only Blaze checkpoints in WebKit,
using the publication fingerprint and the checkpoint's DOM version. Existing
source companions remain the preferred switching position. Supported bookmarks
and annotation endpoints resolve in either engine without changing their stored
strings. Unresolved records stay saved and are excluded from overlap edits.
Blaze can resolve an unloaded source endpoint through its existing chapter
window, restoring the displayed anchor before geometry or checkpoint work.

Conversions run on the publication worker. The matching Blaze document opens
lazily in a bounded chapter window; it supplies the existing location and Kobo
codecs, not display frames, word counts or a persistent cache. Its result cache
is bounded by entry count and stored character/path units. Closing or revoking
the source releases the document through the worker and drops its caches. No
additional WebView or renderer protocol change is needed. Source-restoration
confidence remains separate from page-count confidence.

WebKit uses the shared native writable-state checks, progress reconciliation,
reading intervals, opening status, completion and recent-book handoff. Native
page activity uses confirmed forward source-word deltas when page counts are
unavailable; reflows, filter changes and reverse navigation do not train it.
Local reading pace continues to use canonical source positions independently
of native mapping readiness. Finished writes and later native unread changes
follow the existing bridge and conflict controls.

KOSync prepares an existing Blaze/KOReader position on the worker, compares
remote passages by source order and uses the shared manual/automatic controls.
A pending or failed conversion cannot issue an upload, including during final
handoff. Exact imports complete only after the renderer confirms the destination.
An unresolved or approximate renderer result keeps the confirmed passage and
reports failure through the existing sync controls. Legacy navigation failures
use the existing reading notice, leaving the reader usable. Approximate opening
restoration remains distinguishable in diagnostics and does not replace saved
positions before an explicit reading move.

Validation evidence and paired package receipts are under `build/pag4/f8/`.
Native and instrumented session checks cover actual Kobo-codec conversion,
exact-point reflow, renderer fallback/rollback, shared annotation geometry and
editing, legacy-only restoration and boundary-only saves, and native reading,
finished and later unread transitions. The native quick suite and shared Blaze
regressions pass. The source reader's manual KOSync upload, comparison and resume
pass through the real UI with a controlled HTTP fixture. Dictionary, selection
continuation and image-viewer UI checks also pass with instrumentation. Shared
Sync controls have reader/phone captures for comparison with Blaze; human review
remains pending. Physical F8 UI, storage timing and performance acceptance remain
part of F9.

## Limits and next milestone

These results integrate the supported appearance, source navigation and local
activity controls. F5 source navigation is available without full pagination;
exact page navigation remains conditional on authoritative counts. F6 local
activity, source statistics and completion have functional host and
firmware-4 coverage. F7 dictionary, annotation and image interactions have
functional host coverage, with source geometry checked against the paired ARM
renderer and the host compiled and packaged for Qt 5 firmware. F8 adds source
position interoperability and shared native/KOSync workflows. F9 everyday-reader
acceptance is next and remains unfinished.
The matching frames do not resolve PAG3's nested-source, table, orphan,
`vertical-lr` or authoritative-count limitations. Full firmware UI, physical
performance and panel-refresh acceptance cohorts remain pending.
The smoke samples are functional checks, not a new latency distribution or
memory gate. PAG3's measured spread penalty remains the comparison baseline.

Cache compatibility was reviewed. The fragment-invalidation layout change
already has the PAG3 rendering-policy update. This milestone adds a guarded
paint change and promotes patch selection; it changes neither parsed content
nor saved-data formats. The subsequent F5–F8 host changes retain the existing
book, history and pace formats. Source word measurements and frame image
metadata remain in memory.
The new dependency identity separates binaries. No user data
or disposable cache is cleared.

PAG4.4 continues with refreshed host packages, VirtualNickel and physical Forma
acceptance, including a production-reader performance comparison. Continue under
the user’s unattended approval, recording validation and unresolved limits at
each completed increment.
