/// What one clock= relay carries, and where its location comes from. Pure
/// Dart on purpose: the session handshake and the auto-dim watcher both
/// build payloads, and the tests exercise every branch without a platform.
library;

import 'solar.dart';

class ClockPayload {
  final int nowMin;
  final int sunriseMin;
  final int sunsetMin;

  /// True when no location was available and the 6:00/18:00 fallback was
  /// used — the UI tells the user to grant location for real sun times.
  final bool usedFallbackSun;

  const ClockPayload(this.nowMin, this.sunriseMin, this.sunsetMin,
      {this.usedFallbackSun = false});

  /// The wire command body (no r8w: prefix, no newline).
  String get command => 'clock=$nowMin:$sunriseMin:$sunsetMin';
}

/// The last location fix the app has seen, hydrated from preferences at
/// startup and refreshed opportunistically by the auto-dim controller. A
/// radar-detector user's coordinates move slowly relative to how fast
/// sunrise shifts with distance, so a stale fix stays useful for days.
class LocationCache {
  static double? latitude;
  static double? longitude;

  static bool get hasFix => latitude != null && longitude != null;
}

ClockPayload buildClockPayload(DateTime now, {double? latitude, double? longitude}) {
  final nowMin = now.hour * 60 + now.minute;
  if (latitude == null || longitude == null) {
    // No fix ever: a symmetric 6-18 day. Wrong by up to a few hours at
    // solstice, but it still gives "dim at night, bright at noon".
    return ClockPayload(nowMin, 6 * 60, 18 * 60, usedFallbackSun: true);
  }
  final sun = sunTimesFor(
    when: now,
    latitudeDeg: latitude,
    longitudeDeg: longitude,
    utcOffset: now.timeZoneOffset,
  );
  return ClockPayload(nowMin, sun.sunriseMin, sun.sunsetMin);
}
