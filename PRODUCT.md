# Product

## Register

product

## Users

One person: the device's builder-owner, configuring their R8W Panel — a palm-sized ESP32 gadget with a 6×10 LED matrix face that rides in the car and mirrors a Uniden radar detector. They use the phone app on the couch or standing at the car (often at dusk/night), repainting the gadget's faces, tuning alert colors and K-band behavior, and watching alerts live. Desktop configuration happens separately over USB (`web/serial-panel.html`); the phone app is the everyday companion. Technical user, but the app should never require remembering protocol details.

## Product Purpose

Configure everything about the R8W Panel over Bluetooth so the firmware never needs reflashing: display mode, brightness, per-band colors and enables, K-band hold-off, custom pixel-art screens (the flagship pixel editor), detector pairing, plus a live dashboard mirroring what the panel shows right now. Success: any behavior change the owner wants takes under a minute from the phone, and the pixel editor is genuinely fun to use.

## Brand Personality

Playful gadget-companion. Three words: **friendly, tactile, alive.** The device has personality — it smiles when connected, looks sad in backoff, bobs gently — and the app treats it like a little creature you're dressing up, not an appliance you're administering. Warm and direct microcopy ("Looking for your detector…"), chunky rounded controls, LED previews that glow. Still a competent tool underneath: familiar controls, instant feedback, nothing cryptic.

## Anti-references

- **Gamer RGB aesthetic**: no neon gradients, racing stripes, aggressive angles, or "RGB software" energy (iCUE/Razer Synapse).
- **Dense hacker terminal**: no monospace-everything, cryptic labels, or wall-of-data screens. The serial log exists but stays tucked away.
- The device's own dark-navy USB workbench page is the *desk tool*; the phone app is warmer and friendlier, not a port of it.

## Design Principles

1. **The panel is the hero.** Every screen that can show the real 6×10 art does — glowing, faithful to the compiled firmware art, never a generic icon where a face could be.
2. **Live over abstract.** Changes preview on the physical panel and in-app instantly; sliders and paints apply as you touch them, with revert on failure — never "submit and hope".
3. **Personality in the moments, competence in the layout.** Delight lives in the faces, motion, and copy; structure stays familiar (bottom nav, grouped settings, standard controls).
4. **Honest about the link.** BLE is slow sometimes (the unit stalls ~10–30 s mid-detector-connect); the app says "unit busy…" and keeps state truthful instead of pretending.
5. **Fail soft, never lose work.** Unconfirmed writes revert visibly; the editor never discards paint without asking.

## Accessibility & Inclusion

WCAG AA contrast throughout (body ≥4.5:1); full `prefers-reduced-motion` alternatives (crossfades instead of bobs/pulses); standard ≥44px touch targets. Band identity is always color + text label (band chips say "Ka", "K", …), never color alone.
