/// The sunrise/sunset math against almanac values, plus the payload
/// fallback rules. Tolerances are generous minutes: the panel dims a
/// display, it doesn't navigate.
library;

import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/autodim/clock_payload.dart';
import 'package:r8w_panel/autodim/solar.dart';

void main() {
  void expectNear(int actual, int wantedMin, {int tolerance = 8}) {
    expect((actual - wantedMin).abs() <= tolerance, true,
        reason: 'wanted ~$wantedMin got $actual');
  }

  test('London summer solstice', () {
    final sun = sunTimesFor(
      when: DateTime(2026, 6, 21, 12),
      latitudeDeg: 51.5074,
      longitudeDeg: -0.1278,
      utcOffset: const Duration(hours: 1), // BST
    );
    expectNear(sun.sunriseMin, 4 * 60 + 43);
    expectNear(sun.sunsetMin, 21 * 60 + 22);
    expect(sun.polarDay, false);
    expect(sun.polarNight, false);
  });

  test('New York winter solstice', () {
    final sun = sunTimesFor(
      when: DateTime(2026, 12, 21, 12),
      latitudeDeg: 40.7128,
      longitudeDeg: -74.0060,
      utcOffset: const Duration(hours: -5),
    );
    expectNear(sun.sunriseMin, 7 * 60 + 17);
    expectNear(sun.sunsetMin, 16 * 60 + 32);
  });

  test('Sydney winter (southern hemisphere flips the season)', () {
    final sun = sunTimesFor(
      when: DateTime(2026, 6, 21, 12),
      latitudeDeg: -33.8688,
      longitudeDeg: 151.2093,
      utcOffset: const Duration(hours: 10),
    );
    expectNear(sun.sunriseMin, 7 * 60 + 0);
    expectNear(sun.sunsetMin, 16 * 60 + 53);
  });

  test('equator equinox is a ~12 hour day', () {
    final sun = sunTimesFor(
      when: DateTime(2026, 3, 20, 12),
      latitudeDeg: -0.1807,
      longitudeDeg: -78.4678, // Quito
      utcOffset: const Duration(hours: -5),
    );
    final dayLength = sun.sunsetMin - sun.sunriseMin;
    expectNear(dayLength, 12 * 60 + 7, tolerance: 10);
  });

  test('polar night and polar day use the firmware encodings', () {
    final winter = sunTimesFor(
      when: DateTime(2026, 12, 21, 12),
      latitudeDeg: 69.6492, // Tromsø
      longitudeDeg: 18.9553,
      utcOffset: const Duration(hours: 1),
    );
    expect(winter.polarNight, true);
    // sunrise == sunset: no minute satisfies sunrise <= m < sunset.
    expect(winter.sunriseMin, winter.sunsetMin);

    final summer = sunTimesFor(
      when: DateTime(2026, 6, 21, 12),
      latitudeDeg: 69.6492,
      longitudeDeg: 18.9553,
      utcOffset: const Duration(hours: 1),
    );
    expect(summer.polarDay, true);
    expect(summer.sunriseMin, 0);
    expect(summer.sunsetMin, 1440);
  });

  group('clock payload', () {
    test('no location falls back to 6:00/18:00 and says so', () {
      final p = buildClockPayload(DateTime(2026, 8, 13, 14, 30));
      expect(p.nowMin, 14 * 60 + 30);
      expect(p.sunriseMin, 360);
      expect(p.sunsetMin, 1080);
      expect(p.usedFallbackSun, true);
      expect(p.command, 'clock=870:360:1080');
    });

    test('with a fix the real sun times ride along', () {
      final p = buildClockPayload(
        DateTime(2026, 6, 21, 12),
        latitude: 51.5074,
        longitude: -0.1278,
      );
      expect(p.usedFallbackSun, false);
      // The test host's zone offset feeds the calc, so just sanity-check
      // the shape: a real summer day, sunrise well before sunset.
      expect(p.sunsetMin - p.sunriseMin, greaterThan(14 * 60));
      expect(p.command, startsWith('clock=720:'));
    });
  });
}
