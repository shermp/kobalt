# Viewport and rotation

On devices with automatic rotation, Layout has a lock button to the left of Portrait, Landscape and Both.

- Portrait and Landscape follow both directions of the chosen orientation.
  - Both follows all four directions. Press the lock to keep the exact direction already on screen, including upside down. The padlock closes and the mode stays selected. Press the lock again to resume the mode and enable the choices.
  - Both settings apply to every book and are saved when Layout closes.

## WebKit content placement

The experimental WebKit reader uses the existing horizontal, top and bottom margin
values, converted to reading pixels. Header and footer strips remain outside the body.
WebKit renders the inset content rectangle; the shared reader draws that snapshot at
its confirmed origin and supplies the surrounding paper. Input and returned query
rectangles use the same viewport conversion. Pending appearance requests do not move
the displayed image or its marks.

Adjacent-page thumbnails include the full body and its margins. Their bounded images
are composed on the worker; reading does not allocate an intermediate full-body copy.
WebKit currently renders white paper, including under dark reader chrome. Dark reading
styles and the shared layout controls remain separate appearance-integration work.

WebKit also accepts the existing single-page and landscape spread settings. A spread
advances both leaves together. Its gap follows the existing font-relative column
spacing; outer margins apply to the whole spread. RTL places the first leaf on the
right. Each spine item begins a new spread and an unpaired final leaf stays empty.
Continuous pairing across spine items and optional internal chapter alignment remain
unsupported. Source positions survive gap changes and single/spread transitions.

## Viewport transitions

- Rotation, desktop preset changes and window resizing immediately replace the page text with grey placeholder blocks at half the current font height.
  - The blocks use a subdued grey in both themes. When the transition starts, the reader asks the engine thread for the start of the text on the displayed page. A page turn does not read that text.
  - The transition repeats the sample as word segments, with widths estimated from Unicode character counts and the current text size. Line spacing, margins and destination columns follow the current settings.
  - The sample normally arrives before the first placeholder paint, because the reader asks for it before it lays out its own controls. Until the sample is ready, and when the engine is busy at that moment, the transition uses continuous placeholder lines.
  - They do not predict publisher styling or the final line breaks. Text reflows after the viewport has been stable for 100 ms. The replacement page and its marks appear together.
  - Page gestures and page buttons are ignored until the replacement is ready so they cannot use the old page coordinates.

## Layout reuse when rotating

- The first switch to a new reading viewport lays out the book. Returning to the previous viewport can reuse its layout while the book and text settings stay unchanged. The source reading position stays the same across both switches. The cache uses actual dimensions and column geometry, so another window size or safe area can require layout again.

- The reader retains one alternate layout within a memory budget.
  - A text-setting change, an idle book or a layout above the budget uses normal layout on the next switch. A rotation that changes the engine’s document structure also needs normal layout. Page painting still runs for the selected viewport.
  - Layout reuse does not keep page pictures for both orientations or preload the other orientation.
