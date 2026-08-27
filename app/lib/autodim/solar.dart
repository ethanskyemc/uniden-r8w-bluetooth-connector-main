/// Sunrise/sunset from date and place — the NOAA solar-calculator
/// formulas, pure Dart. Feeds the clock= relay, so the output uses the
/// firmware's encoding: minutes since local midnight, day iff
/// sunrise <= now < sunset, with 0/1440 for "sun never sets" and equal
/// values for "sun never rises" (the polar edges).
library;

import 'dart:math' as math;

class SunTimes {
  /// Minutes since local midnight, already in the firmware's grammar.
  final int sunriseMin;
  final int sunsetMin;
  final bool polarDay;
  final bool polarNight;

  const SunTimes(this.sunriseMin, this.sunsetMin,
      {this.polarDay = false, this.polarNight = false});

  @override
  String toString() => polarDay
      ? 'polar day'
      : polarNight
          ? 'polar night'
          : 'sun ${_hhmm(sunriseMin)}-${_hhmm(sunsetMin)}';

  static String _hhmm(int m) =>
      '${(m ~/ 60).toString().padLeft(2, '0')}:'
      '${(m % 60).toString().padLeft(2, '0')}';
}

double _rad(double deg) => deg * math.pi / 180.0;
double _deg(double rad) => rad * 180.0 / math.pi;

/// Sunrise and sunset for the local calendar day of [when] at the given
/// coordinates. [utcOffset] is the local zone's offset for that day
/// (DateTime.timeZoneOffset); longitude is degrees east, latitude degrees
/// north. Accuracy is a minute or two — plenty for a display dimmer.
SunTimes sunTimesFor({
  required DateTime when,
  required double latitudeDeg,
  required double longitudeDeg,
  required Duration utcOffset,
}) {
  // Julian day for the date, then the NOAA solar position evaluated at
  // local solar noon (good enough: the terms drift minutes per month).
  var y = when.year;
  var m = when.month;
  final d = when.day;
  if (m <= 2) {
    y -= 1;
    m += 12;
  }
  final a = y ~/ 100;
  final b = 2 - a + a ~/ 4;
  final julianDay = (365.25 * (y + 4716)).floorToDouble() +
      (30.6001 * (m + 1)).floorToDouble() +
      d +
      b -
      1524.5;
  final tzMinutes = utcOffset.inMinutes.toDouble();
  final julianCentury =
      (julianDay + 0.5 - tzMinutes / 1440.0 - 2451545.0) / 36525.0;

  final meanLong = (280.46646 +
          julianCentury * (36000.76983 + julianCentury * 0.0003032)) %
      360.0;
  final meanAnom = 357.52911 +
      julianCentury * (35999.05029 - 0.0001537 * julianCentury);
  final eccent = 0.016708634 -
      julianCentury * (0.000042037 + 0.0000001267 * julianCentury);
  final eqOfCenter = math.sin(_rad(meanAnom)) *
          (1.914602 - julianCentury * (0.004817 + 0.000014 * julianCentury)) +
      math.sin(_rad(2 * meanAnom)) * (0.019993 - 0.000101 * julianCentury) +
      math.sin(_rad(3 * meanAnom)) * 0.000289;
  final trueLong = meanLong + eqOfCenter;
  final appLong = trueLong -
      0.00569 -
      0.00478 * math.sin(_rad(125.04 - 1934.136 * julianCentury));
  final meanObliq = 23.0 +
      (26.0 +
              (21.448 -
                      julianCentury *
                          (46.815 +
                              julianCentury *
                                  (0.00059 - julianCentury * 0.001813))) /
                  60.0) /
          60.0;
  final obliqCorr = meanObliq +
      0.00256 * math.cos(_rad(125.04 - 1934.136 * julianCentury));
  final declination =
      _deg(math.asin(math.sin(_rad(obliqCorr)) * math.sin(_rad(appLong))));

  final varY = math.tan(_rad(obliqCorr / 2)) * math.tan(_rad(obliqCorr / 2));
  final eqOfTime = 4.0 *
      _deg(varY * math.sin(2 * _rad(meanLong)) -
          2 * eccent * math.sin(_rad(meanAnom)) +
          4 *
              eccent *
              varY *
              math.sin(_rad(meanAnom)) *
              math.cos(2 * _rad(meanLong)) -
          0.5 * varY * varY * math.sin(4 * _rad(meanLong)) -
          1.25 * eccent * eccent * math.sin(2 * _rad(meanAnom)));

  // 90.833°: the official sunrise zenith (refraction + solar radius).
  final cosHourAngle = math.cos(_rad(90.833)) /
          (math.cos(_rad(latitudeDeg)) * math.cos(_rad(declination))) -
      math.tan(_rad(latitudeDeg)) * math.tan(_rad(declination));
  if (cosHourAngle < -1.0) {
    return const SunTimes(0, 1440, polarDay: true);
  }
  if (cosHourAngle > 1.0) {
    return const SunTimes(0, 0, polarNight: true);
  }
  final hourAngleDeg = _deg(math.acos(cosHourAngle));

  final solarNoonMin = 720.0 - 4.0 * longitudeDeg - eqOfTime + tzMinutes;
  final sunrise = (solarNoonMin - 4.0 * hourAngleDeg).round();
  final sunset = (solarNoonMin + 4.0 * hourAngleDeg).round();
  // A zone far from its natural meridian can push a few minutes over the
  // edges; clamp into the firmware's ranges rather than wrap a day.
  return SunTimes(sunrise.clamp(0, 1439), sunset.clamp(1, 1440));
}
