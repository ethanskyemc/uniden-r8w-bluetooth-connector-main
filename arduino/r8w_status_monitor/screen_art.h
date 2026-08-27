#pragma once

// Pixel art for every screen the status monitor can show. THIS FILE IS THE
// DRAWING BOARD: edit the grids below and rebuild — nothing else needs to
// change, and the display logic never needs touching.
//
// Every screen is exactly 6 rows of exactly 10 characters, top row first,
// column 0 on the left as the panel is mounted. Characters:
//
//   .     off
//   #     lit — the screen's color comes from the code (link-state hue on
//         faces, warm amber on the greeting, band color on alert screens:
//         Ka red, K amber, X green, others gray, laser full-brightness red)
//   1-8   strength cell (alert screens): lights in the band color while the
//         alert's reported strength is at least this digit
//
// Faces, the greeting, and the direction overlays use only '.' and '#'; a
// digit drawn there simply stays dark. A malformed grid (wrong row length,
// unknown character, missing row) fails the compile with a message naming
// the screen.
//
// The connected face bobs one row down and back: keep its bottom row empty
// or that row will clip on every other bob.
//
// Alert screens: the strongest, most severe displayed alert owns the whole
// panel (laser > Ka > K > X > other). Alerts the detector reports muted are
// never displayed at all, so there is nothing to draw for them — except
// laser, which always displays regardless of mute state. Laser is drawn at
// full-brightness red and bypasses the current limiter — an all-# laser
// screen is by far the brightest thing the panel can do (~1.2 A), so keep
// the supply sized for it.

namespace screen_art {

// ------------------------------------------------------------- link faces

// Scanning (blue): wide-eyed, watching for a detector.
inline constexpr const char* face_scanning[] = {
    ".##....##.",
    ".##....##.",
    "..........",
    "...####...",
    "..........",
    "..........",
};

// Connecting (amber): >< effort.
inline constexpr const char* face_connecting[] = {
    ".#......#.",
    "..#....#..",
    ".#......#.",
    "..........",
    "....##....",
    "..........",
};

// Connected: ^^ smile — green for the first 5 s of a link, then white.
// Bobs one row down and back; keep the bottom row empty.
inline constexpr const char* face_connected[] = {
    "..#....#..",
    ".#.#..#.#.",
    "..........",
    "...#..#...",
    "....##....",
    "..........",
};

// Backoff or enrollment fault (red): sad.
inline constexpr const char* face_backoff[] = {
    ".#......#.",
    "..#....#..",
    "..........",
    "....##....",
    "...#..#...",
    "..........",
};

// Phone re-pairing window open (magenta, pulsing): singing — calling out
// for its phone. Drawn while the BOOT-hold / phone-window! window accepts
// a new owner phone.
inline constexpr const char* face_pairing[] = {
    ".##....##.",
    ".##....##.",
    "..........",
    "....##....",
    "...#..#...",
    "....##....",
};

// Boot greeting, faded in and out in warm amber.
inline constexpr const char* greeting[] = {
    "..........",
    "..##..##..",
    "..........",
    ".#......#.",
    "..#....#..",
    "...####...",
};

// ----------------------------------------------------------- alert screens

// K band (amber): surprised face on the left, strength meter along the
// bottom.
inline constexpr const char* alert_k[] = {
    ".#..#.....",
    "..........",
    "..##......",
    ".#..#.....",
    "..##......",
    ".12345678.",
};

// Ka band (red).
inline constexpr const char* alert_ka[] = {
    ".#..#.....",
    "..........",
    "..##......",
    ".#..#.....",
    "..##......",
    ".12345678.",
};

// X band (green).
inline constexpr const char* alert_x[] = {
    ".#..#.....",
    "..........",
    "..##......",
    ".#..#.....",
    "..##......",
    ".12345678.",
};

// MRCD/MRCT/RT3/RT4 and anything else unrecognized (gray).
inline constexpr const char* alert_other[] = {
    ".#..#.....",
    "..........",
    "..##......",
    ".#..#.....",
    "..##......",
    ".12345678.",
};

// Laser: full-brightness red, uncapped — the whole panel by default.
inline constexpr const char* alert_laser[] = {
    "##########",
    "##########",
    "##########",
    "##########",
    "##########",
    "##########",
};

// ----------------------------------------- direction screens (R8/R8W only)

// Full alert screens that replace the band screen when a confirmed R8/R8W
// reports a direction and exactly one alert is displayed. Drawn in the band
// color, strength cells and all. The default art keeps the same surprised
// face on the left and adds the direction arrow on the right. R4/R4W and
// R3/R3W never see these.

// Front: face plus an up arrow — open head (no pixel between the two outer
// head pixels), tail running through.
inline constexpr const char* direction_front[] = {
    ".#..#..#..",
    "......#.#.",
    "..##...#..",
    ".#..#..#..",
    "..##......",
    ".12345678.",
};

// Rear: face plus a down arrow, same open head.
inline constexpr const char* direction_rear[] = {
    ".#..#.....",
    ".......#..",
    "..##...#..",
    ".#..#.#.#.",
    "..##...#..",
    ".12345678.",
};

// Side: face plus a double-headed arrow with open heads (the protocol does
// not say left or right).
inline constexpr const char* direction_side[] = {
    ".#..#.....",
    "......#.#.",
    "..##.#.#.#",
    ".#..#.#.#.",
    "..##......",
    ".12345678.",
};

}  // namespace screen_art
