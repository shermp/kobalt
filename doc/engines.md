# Rendering engines

Blaze is Kobalt’s EPUB rendering engine. It is a hard fork of KOReader’s CREngine, which grew out of CoolReader. Kobalt maintains the fork in this repository and builds it for Kobo, Android and desktop. See [source provenance and licenses](engines/blaze.md).

## Status

The reader opens books through the [Engine interface](../src/engine/engine.h). The [Blaze adapter](../src/engine/blaze/adapter/) translates reader operations into library calls. The [library](../src/engine/blaze/crengine/) owns the EPUB document, fonts, shaping and page layout. Its file names, build target and XPointer format reflect its CREngine ancestry.

The Rendering engine setting selects how Blaze lays out the book.

| Mode | What happens when a book opens |
| --- | --- |
| Hybrid (default) | Blaze opens at the saved passage using chapter layout, then prepares the whole book in the background. The reader adopts the completed layout on a page turn. Another appearance or a rotation goes back to the chapter, and the whole book follows again. |
| More accurate | Blaze lays out the whole book before it opens. The reader has exact page numbers from the start. |
| Fast | Blaze keeps using chapter layout. This exercises reading, search and navigation while whole-book pages are unavailable. |

Some content needs whole-book layout even in chapter mode, including linked footnotes when the reader shows them below the text. See [reader settings](reader/settings.md), [navigation](reader/navigation.md) and [layout validation](validation/layout.md).

## Experimental WebKit reader

Blaze is the default. The profile preference `rendering_engine` selects `blaze` or `webkit` for the next book opening; missing or invalid values use Blaze. It is independent of Blaze's `rendering_mode`. Kobo discovers an executable `wpe/run` at the Kobalt installation root, but installing it does not activate WebKit. A selected renderer that is missing, or a build without WebKit support, reports an installation error without rejecting the publication or changing the saved preference. [Kobo build and packaging](building.md#kobo)

`KOBALT_WPE_RENDERER` is an explicit developer override and takes precedence over the profile choice. On Linux desktop, point it to the executable renderer launcher. The opening resolves this choice once. Settings > System > Engine is available from either engine and saves the preference for the next opening. A failed WebKit opening offers **Open with Blaze**, which retries that book and requested passage once while preserving the profile's WebKit choice. This option is unavailable while a developer override forces WebKit. The packaged Kobo profile uses `.adds/kobalt/userdata/settings.json`.

Only Blaze currently keeps a reusable closed document. A WebKit choice skips background Blaze preloading. Switching a retained Blaze session to WebKit drops the unused document through its existing worker-owned deleter.

For configuration-file recovery, close the reader, set `rendering_engine` to `blaze` in the profile settings and reopen the book. Remove any `KOBALT_WPE_RENDERER` override as well.

The retained renderer uses native page pagination, including publisher page breaks and `(overflow-block: paged)`. The selected SDK patches and known count, fragmentation and writing-mode limits are documented in [native pagination adoption](webkit/WPE-PAG4.md).

WebKit keeps one WebView, follows the shared reader's display refresh and damage rules, and uses shared bookmark, annotation and selection presentation. The shared Text, Layout and Settings panels provide supported appearance choices, presets, defaults and interface settings. Zen mode uses its normal focused menu and Settings page. Hold a word in ordinary reading to look it up in the dictionary. The reader can preview an adjacent page and return to the confirmed frame. Viewport margins and single/spread requests use the shared geometry, source position and font-relative spacing settings; each spine item begins a new spread.

Appearance previews and native word/paragraph-spacing comparisons borrow that same
retained view. Applying or canceling a draft keeps the authoritative passage;
temporary comparisons use the current publication. Unsupported synthetic
thickness, Bold Mode, tracking, hanging punctuation, vertical
justification and chapter-start alignment controls stay hidden and their saved
values survive other edits. Native Settings writes use the profile writer
asynchronously. A resolved source chapter map supplies estimated chapter lengths
and percentages in Stats and source navigation in the book map. Local reading
time/history and source-based completion use the shared activity owner. Source
text measurements supply estimated word totals, local pace and remaining time
without whole-book layout. Unavailable measurements remain blank. Native Kobo
progress/activity and KOSync use the shared reconciliation and lifecycle controls.
A worker opens a matching Blaze chapter document only when a legacy or platform
position needs conversion. Exact mappings can be synchronized; failed conversions
keep saved positions and annotations. The helper produces no displayed frames
or persistent cache, and the renderer never receives platform position formats.

Hide non-linear fragments filters ordinary WebKit traversal using OPF spine
linearity. The complete admitted spine and source paths remain unchanged, so
links, Chapters, bookmarks and saved positions can still open skipped content.
Known filtered page totals omit those sections; an intentionally visited hidden
section has no page index in that filtered total. Inline asides remain visible.

WebKit uses the shared dictionary, saved-word and annotation workflows. Dictionary
context comes from bounded source sentences; words split by ordinary inline
formatting retain their source endpoints. Selection handles continue across pages
and adjacent spine sections when the source excerpt is available. Unknown legacy
anchors stay saved when the worker cannot translate them exactly.

Footnote previews retain basic paragraph, list and emphasis formatting in the
shared popup. Admitted PNG, JPEG, GIF and WebP resources open through the shared
image viewer. Visible image geometry travels with the confirmed frame; its
metadata stays beside the leased pixels. Inspection decodes the admitted resource
on the worker, without another WebView or a copy of the reading frame. Inline
artwork without an extractable admitted resource remains on the reading page.

Confirmed font family, size and line spacing save per book without a page turn. Text size
uses the shared density-aware 6–48 pt range, and line spacing uses 100–300%.
Both reflow around the current source location.
The host and renderer require wire version 15 together; older renderer installations
are rejected cleanly.

Native normalization exposes publisher margins, bounded chapter-start spacing,
text colors and light weights in the shared Styling panel. Colors use the retained
palette path; layout rules reflow around the source anchor. Disabling a rule
restores publisher styling. Opening-letter and paragraph DOM transformations and
their combined normalization presets stay hidden, with their saved values kept.
See [Book styles](reader/book-styles.md#experimental-book-normalization) for scope.

Native WebKit reads `userstyle.css` on the opening worker, using the same 256 KiB
limit and unusable-file fallback as Blaze. The opening owns those bytes until
closing, including appearance previews and chapter changes. Bounded,
acknowledged control messages install the CSS at WebKit's user origin before
the first load. No stylesheet file path is sent to the renderer, and the
publication broker and content security policy still govern resources.
See [Custom book styles](reader/book-styles.md#custom-book-styles) for precedence.

WebKit resolves publisher font declarations against Kobalt's shared reading and
fallback font files, including decoded firmware and eligible sideloaded fonts.
Its catalog includes collection families beyond the first face, including the
bundled regional CJK faces. Blaze retains its existing discovery and registration path.
The shared serif, sans-serif and monospace preferences resolve through native
WebKit settings. Bundled defaults apply to publications without admitted embedded
fonts; an unset serif or sans-serif override retains native publisher defaults
when embedded fonts are present. Explicit named and embedded faces keep precedence.
The per-opening Fontconfig view is prepared and released on the worker; font bytes
remain under existing asset ownership. A selected family overrides ordinary text;
Publisher Fonts removes that override. Headings, code, MathML and SVG retain
protected styling. Unavailable saved choices keep their names while displaying a
fallback. Generic choices save globally and remain separate from per-book text
and last-used typography. Available variable weight and optical-size axes use
the shared Text controls. Presets and defaults ignore axes absent from the
selected font while retaining their saved values.

| Upstream behavior | WebKit integration |
| --- | --- |
| Publication metadata and cover preferences | Title, author and contents come from the admitted EPUB. A cover request honors host or embedded preference and uses the other available source as fallback. Embedded covers use the admitted manifest and the shared image decoder. |
| Main-text ranges | Manual chapter choices and explicit EPUB 3 landmark or EPUB 2 guide defaults use native source boundaries. Source percentages stay estimates; the range does not supply a main-text page offset or total. Inline semantic and narrative inference remain unavailable. |
| Deferred navigation | Marks in unloaded spine items remain selectable by their fingerprint-bound source position. ToC selection and chapter percentage follow resolved source ranges, including nested entries; unvisited fragment targets remain unknown. Chapter page fields require a proved whole-spine ToC range; raw spine counts stay available for navigation. Source progress and percentage navigation are available immediately; layout observations remain estimates. Publisher labels use admitted page-list targets. A confirmed Nickel unread reset clears the supported shared position. Direct Nickel position import and writeback use Blaze. |
| Appearance previews | The requested font size, viewport and density-converted outer margins reach the first render. Later changes reflow around the current source location. Confirmed frames own their content origin and full body size; the shared painter places the smaller snapshot directly. Isolated appearance previews and the full typography and layout settings panels remain Blaze features. |
| Display efficiency | The shared display path batches refreshes and compares the confirmed image with the previous image. Precomputing damage and changing the two-slot buffer would need separate device measurements. |
| Pagination persistence | WebKit holds per-spine layout observations in memory for the current layout, retaining estimated confidence. Persisting them needs a WebKit layout key covering the runtime, fonts and layout inputs. Blaze's saved page estimates, publisher labels and main-text boundaries do not supply WebKit page numbers. |

See the [WebKit implementation plan](webkit/IMPLEMENTATION-PLAN.md) and [DOM-M5 measurements](webkit/WPE-DOM-M5.md).

## Hybrid on Kobo

Most Kobo models use one processor core, including the Clara BW. KOReader’s device table marks only the Elipsa, the Sage, the Elipsa 2E, the Libra Colour and the Clara Colour as multi-core. On one core, the reader window, the engine worker and the whole-book build share that core with each other and with Nickel. A Kobo is about 25 to 40 times slower than the Mac for layout work (see [Cost](engines/migration.md#cost)). Hybrid stays fast on these devices because of the rules below. Keep them when you change Blaze, its adapter or the reading session.

### The reader comes first

- Background work runs in short steps and stops when other work waits. The engine worker counts each request from another thread, `engineWorkRequests()` in [engine_worker.h](../src/engine/engine_worker.h). Idle work checks that count between steps. A tap during a page estimate waits for the current 8 KB part. A whole-book build yields at its next stop check. A parsed-book cache step has a 20 ms budget. When saving nodes, Blaze returns to the idle loop after each numbered block. A waiting page turn can run before the next block. Styles, the table of contents and the page map can still take longer than the budget. The final cache flush has no time limit.
- The whole-book build runs on its own thread, but never at the same time as the engine worker. The two threads hand the engine to each other, so the build adds no second busy thread. Any queued engine work parks the build at its next stop check, not only a page turn. The next quiet moment continues the build where it stopped, so no work is lost. See `FullBuild` in [reader_source.cpp](../src/engine/blaze/adapter/reader_source.cpp).
- The engine worker and the whole-book build have a stack of 8 MiB on every platform, `engineThreadStackBytes` in [engine_worker.h](../src/engine/engine_worker.h). Layout calls itself once for each nested element, and the default stack of a secondary thread differs between platforms: 524 KiB on macOS and the process stack limit on Linux. Blaze also stops creating elements below 56 levels, which keeps the deepest text in reach of search.
- A step that is not needed for the next page waits for idle time. The documents that a turn or an appearance change replaced are destroyed after the neighbour pages, because their teardown can write the parsed-book cache. While the reader shows the whole book, the parsed-book cache is written in idle steps, so closing has little left to write.
- A change of appearance or a rotation goes back to the chapter. A new layout of the whole book would hold up the reader. The whole book follows in the background.
- A next slice that a tap stops keeps the pages that it drew, so the turn does not draw them again.
- When the whole book is ready, idle time prepares the turn that adopts it. The whole book goes to the page on screen and draws the page after it, with the changed rectangle against the page on screen, the targets of its links and the pages of its contents. The turn then only changes documents. A close request stops preparation at its next check. If the reader returns to the book, preparation resumes. In two columns the whole book can pair the columns into screens otherwise than the chapter. A turn stays in the chapter if switching would repeat or skip a column. A numbered jump uses the chapter’s page number and switches only if the whole book shows the same spread. A jump to a passage can switch directly. A turn or jump that stays in the chapter keeps its layout, so lookups such as bookmark pages stay valid. They start again when a frame of the whole book reaches the reader. The whole book keeps the chapter files that the Nickel position codec parsed for the chapter, because that cache belongs to the open book. A turn in the chapter moves the page on screen, and the next idle moment prepares again. A backward turn draws its page itself.

### Do each piece of work once

- The text measurements of the page estimate, search and links do not depend on the layout. A new document of the same book takes them over, so an appearance change does not measure the book again.
- A selection that spans chapters reads its text one chapter at a time on the engine worker. To draw a saved highlight, the chapter layout first checks whether the range intersects the page. It checks unfamiliar endpoints against their source chapters and keeps the result for later turns with the same appearance. Only the displayed chapter supplies glyph rectangles and handles.
- The contents place a spine item without a layout at its start, or by its characters. Neither needs a read of its XHTML.
- The whole-book build finds the start of each spine item while it builds, in one walk over the fragments. A page turn does not wait for that later.
- The Nickel position code parses a chapter source once and keeps its text once, with a range for each ID. The reader asks for the place of every page, mostly in the same chapter.
- Search rules out chapters by their runs of text before it searches them.
- The user style sheet is hashed once per change, not on each turn. To find whether a link goes to a note, the reader reads each attribute of the target’s ancestors once, not once for each note keyword.
- Large inputs load on first use. The bundled CJK collection opens when text requests a CJK face. Hyphenation patterns for a language load when text in that language first needs them.

### Start from what is already known

- Before it measures, Hybrid tries the whole book from the parsed-book cache. That needs no parsing and has the real pages. Without a cache file the try ends at once.
- The `page_estimate` record keeps the real pages of each spine item for the settings of chapter mode, so a book that opens again shows its counts at once. After an appearance change, the slices keep the opening slice size, so that the saved record still fits. See [Saved](engines/migration.md#saved).
- The engine has room for 16 documents. The whole-book build goes on only while three are free. It drops the kept units first, and without room it waits for a later idle moment.

### Repaint only for a visible change

Each refresh costs processor time and an e-ink update. Estimate rounds publish to the session without drawing the page. A round that changes nothing that the reader shows does not refresh it. Once the page fields show numbers, the reader refreshes for them twice at most: when Calculating… changes to an estimate, and when the counts become exact. Other rounds wait for the next page turn.

### Build interface parts in quiet time

The reader builds the Text and Layout panels first, then Settings, one panel at a time and only after 2 seconds without input. A panel that opens before then is built when it opens. Text preset tiles are drawn on a fixed canvas without a sample document. A tile that is drawn in the background gives way when reader work is queued, such as a chapter jump, and is drawn again after that work.

### Nickel needs the processor too

Nickel's event thread runs with idle priority (`SCHED_IDLE`). While Kobalt keeps the processor busy, for example with the whole-book build, that thread gets no time. Never wait for it on a path that the user waits for. [Sync data](sync-data.md#reading-time) explains how the close avoids it.

### Measure as on a device

`KOBALT_KOBO_EMULATION=20` makes each engine job on a desktop take about 20 times as long. The worker sleeps for the added time instead of using the processor. So it shows when work stops and how long a tap waits, but not two threads that compete for one core. Check that on a single-core Kobo. The Book status field of the header and footer shows the progress of the background layout and the last turn time. Diagnostics record each background step as `engine-work-start` and `engine-work-end`, and each panel opening as `panel-open` (see [Release evaluation](release-evaluation.md)).

## Engines and revisions

Blaze was imported from the local `koblaze` revision `6d3946edf08ef69afe19a3c457b88af126ae64aa`. Its upstream base is `koreader/crengine` at `4ce1aed17e9d7852e047e0b9b0bf6a637486fd97`. It also includes later upstream changes, up to the revision that [Bringing in upstream changes](engines/blaze.md#bringing-in-upstream-changes) records. Changes since the import are in Kobalt’s Git history.

The original audit also examined Crosspoint at `0333cbbe4649f80afafe83061bf1afe9fd372fcf`. The [dependency inventory](engines/inventory.md), [compatibility comparison](engines/compatibility.md), [proposed contract](engines/contract.md) and [migration plan](engines/migration.md) record the design work that preceded Blaze. Kobalt ships Blaze as its only engine.
