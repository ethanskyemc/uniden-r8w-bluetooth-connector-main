# Design

Visual system for the R8W Panel companion app. Canonical implementation:
`web/app-mockup.html` (the Flutter app copies it screen-for-screen). The
desktop USB page `web/serial-panel.html` is a separate, older surface with
its own cooler navy look; do not mix the two.

## Theme

Dark, warm, playful. The gadget's glowing LED art is the hero on every
screen; the surrounding UI is a quiet warm-charcoal stage for it. Friendly
but competent: standard controls, instant feedback, personality carried by
the faces, motion, and microcopy rather than decoration.

## Color

All OKLCH. Warm plum-charcoal neutrals (hue ~315), one warm amber accent.

| Token | Value | Use |
|---|---|---|
| `--bg` | `oklch(0.17 0.02 320)` | app background |
| `--surface` | `oklch(0.22 0.025 315)` | cards |
| `--surface-2` | `oklch(0.27 0.03 312)` | controls, elevated |
| `--line` | `oklch(0.32 0.03 312)` | hairline dividers |
| `--ink` | `oklch(0.95 0.012 320)` | primary text |
| `--muted` | `oklch(0.74 0.03 315)` | secondary text (AA on surface) |
| `--faint` | `oklch(0.58 0.03 315)` | tertiary labels, ≥12px only |
| `--accent` | `oklch(0.8 0.15 65)` | warm amber: primary actions, selection, active tab |
| `--accent-ink` | `oklch(0.24 0.05 65)` | text on accent |
| `--well` | `oklch(0.13 0.012 300)` | LED grid wells (darkest thing on screen) |

State/band hues (chips always pair color with a text label, never color
alone): scanning `#56a8ff`, connecting `#ffb04d`, connected `#5fdd85`,
backoff `#ff6b7a`, Ka `#ff6b6b`, K `#ffb04d`, X `#5fd97d`, laser `#ff5247`,
other `#aab0bf`, pairing `#e879f9`.

LED art colors come from the firmware hues passed through `boost()`
(ported from `serial-panel.html`), never from the UI palette.

## Typography

One family: **Nunito** (Google Fonts) with `ui-rounded, "SF Pro Rounded",
system-ui` fallbacks — a deliberate single-family product-register choice.
Weights: 500 body, 700 labels/rows, 800 headings/buttons/chips. Fixed rem
scale, tight steps: 22px page titles, 15px body, 13px secondary, 11.5px tab
labels. No display font, no monospace (the device log is styled body text).

## Shape & components

- Radii: cards 20px, controls 14px, chips/switches pill, LED cells 26%.
- Cards on `--surface`, no borders; hairline `--line` between rows inside.
- Full-width pill buttons: accent (primary), `--surface-2` (ghost),
  desaturated red `oklch(0.36 0.09 22)` (danger).
- Switches: 50×30 custom, accent when on, `.locked` at 55% for safety rules.
- Segmented control for binary modes; two-up "mode cards" with live LED
  minis for the display-mode choice.
- LED grid (`.led`): the signature component — dark well, rounded cells,
  lit cells get `box-shadow` glow of their own color. Sizes: 6px minis,
  10px tiles, 16px previews, 26px dashboard mirror, 30px editor grid.
- Toasts bottom-center above the tab bar; bottom sheets for destructive
  confirms (unpair), never modals mid-screen.

## Motion

150–260 ms, `cubic-bezier(.22,1,.36,1)` (ease-out). Motion conveys state
only: screen crossfade+6px rise, connected-face bob (square-wave, 1432 ms,
mirrors firmware), pairing-face pulse, blip flash (stretched from the
device's 80 ms to ~160 ms so it reads on screen), banner dot pulse while
"unit busy". Full `prefers-reduced-motion` kill switch.

## Voice

Warm, direct, second person, about the gadget as a character: "the panel
wears its idle face", "dark until something matters". Never cryptic, never
babyish. Explain BLE quirks honestly ("unit busy, mid-chat with the
detector…"). Sparing em-dashes.
