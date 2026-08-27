/// Dart mirror of the firmware's compiled screen art
/// (arduino/r8w_status_monitor/screen_art.h) — the "Reset to default"
/// source in the editor. Keep the two files in step when either changes.
///
/// Editing hint carried over from the firmware: the connected face bobs one
/// row down and back, so its bottom row should stay empty or it clips.
library;

import 'models.dart';

const _meterRow = '.12345678.';
const _blank = '..........';

const Map<ScreenId, List<String>> defaultScreenRows = {
  ScreenId.greeting: [
    _blank,
    '..##..##..',
    _blank,
    '.#......#.',
    '..#....#..',
    '...####...',
  ],
  ScreenId.faceScanning: [
    '.##....##.',
    '.##....##.',
    _blank,
    '...####...',
    _blank,
    _blank,
  ],
  ScreenId.faceConnecting: [
    '.#......#.',
    '..#....#..',
    '.#......#.',
    _blank,
    '....##....',
    _blank,
  ],
  ScreenId.faceConnected: [
    '..#....#..',
    '.#.#..#.#.',
    _blank,
    '...#..#...',
    '....##....',
    _blank,
  ],
  ScreenId.faceBackoff: [
    '.#......#.',
    '..#....#..',
    _blank,
    '....##....',
    '...#..#...',
    _blank,
  ],
  ScreenId.facePairing: [
    '.##....##.',
    '.##....##.',
    _blank,
    '....##....',
    '...#..#...',
    '....##....',
  ],
  ScreenId.alertK: [
    '.#..#.....',
    _blank,
    '..##......',
    '.#..#.....',
    '..##......',
    _meterRow,
  ],
  ScreenId.alertKa: [
    '.#..#.....',
    _blank,
    '..##......',
    '.#..#.....',
    '..##......',
    _meterRow,
  ],
  ScreenId.alertX: [
    '.#..#.....',
    _blank,
    '..##......',
    '.#..#.....',
    '..##......',
    _meterRow,
  ],
  ScreenId.alertOther: [
    '.#..#.....',
    _blank,
    '..##......',
    '.#..#.....',
    '..##......',
    _meterRow,
  ],
  ScreenId.alertLaser: [
    '##########',
    '##########',
    '##########',
    '##########',
    '##########',
    '##########',
  ],
  ScreenId.directionFront: [
    '.#..#..#..',
    '......#.#.',
    '..##...#..',
    '.#..#..#..',
    '..##......',
    _meterRow,
  ],
  ScreenId.directionRear: [
    '.#..#.....',
    '.......#..',
    '..##...#..',
    '.#..#.#.#.',
    '..##...#..',
    _meterRow,
  ],
  ScreenId.directionSide: [
    '.#..#.....',
    '......#.#.',
    '..##.#.#.#',
    '.#..#.#.#.',
    '..##......',
    _meterRow,
  ],
};
