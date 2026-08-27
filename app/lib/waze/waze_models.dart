/// Nearby Waze live-map reports, parsed and ranked for the HUD strip.
/// Pure Dart so tests never touch HTTP or GPS.
library;

import 'dart:convert';
import 'dart:math' as math;

/// Firmware `waze_text` cap (NUL-terminated 48-byte buffer).
const int kWazeHudMaxChars = 47;

/// Ignore reports farther than this; a radar HUD is not a city-wide map.
const double kWazeMaxRangeKm = 3.2;

/// How long one report owns the HUD. Matches firmware `kWazeExpiryMs`.
const Duration kWazeHudHold = Duration(seconds: 90);

enum WazeKind { police, camera, accident, closed, other }

class WazeAlert {
  final WazeKind kind;
  final String subtype;
  final String street;
  final double latitude;
  final double longitude;
  /// SABRE `alert_id` when present; otherwise a lat/lon key.
  final String? id;

  const WazeAlert({
    required this.kind,
    this.subtype = '',
    this.street = '',
    required this.latitude,
    required this.longitude,
    this.id,
  });

  /// Stable across distance-label jitter so the 90 s hold is one report.
  String get identity {
    final raw = id?.trim();
    if (raw != null && raw.isNotEmpty) return raw;
    return '${kind.name}:${latitude.toStringAsFixed(4)}:${longitude.toStringAsFixed(4)}';
  }
}

class GeoFix {
  final double latitude;
  final double longitude;
  const GeoFix(this.latitude, this.longitude);

  /// North America, roughly: Waze's `na` live-map environment.
  bool get isNorthAmerica => longitude >= -170 && longitude <= -30;
}

class WazePick {
  final WazeAlert alert;
  final double distanceKm;
  final String hudText;
  const WazePick(this.alert, this.distanceKm, this.hudText);
}

WazeKind classifyWazeType(String type) {
  final t = type.toUpperCase();
  if (t.contains('POLICE')) return WazeKind.police;
  if (t.contains('CAMERA')) return WazeKind.camera;
  if (t.contains('ACCIDENT') || t.contains('CRASH')) return WazeKind.accident;
  if (t.contains('ROAD_CLOSED') || t == 'CLOSED') return WazeKind.closed;
  return WazeKind.other;
}

int wazeKindRank(WazeKind kind) => switch (kind) {
      WazeKind.police => 4,
      WazeKind.camera => 3,
      WazeKind.accident => 2,
      WazeKind.closed => 1,
      WazeKind.other => 0,
    };

String wazeKindLabel(WazeKind kind) => switch (kind) {
      WazeKind.police => 'Police',
      WazeKind.camera => 'Cam',
      WazeKind.accident => 'Crash',
      WazeKind.closed => 'Closed',
      WazeKind.other => 'Waze',
    };

double haversineKm(GeoFix a, GeoFix b) {
  const radiusKm = 6371.0;
  final dLat = _rad(b.latitude - a.latitude);
  final dLon = _rad(b.longitude - a.longitude);
  final sinLat = math.sin(dLat / 2);
  final sinLon = math.sin(dLon / 2);
  final h = sinLat * sinLat +
      math.cos(_rad(a.latitude)) * math.cos(_rad(b.latitude)) * sinLon * sinLon;
  return 2 * radiusKm * math.asin(math.sqrt(h.clamp(0.0, 1.0)));
}

double _rad(double deg) => deg * math.pi / 180.0;

/// Parse a Waze live-map / TGeoRSS JSON body. Unknown shapes yield [].
List<WazeAlert> parseWazeAlerts(String body) {
  final decoded = jsonDecode(body);
  if (decoded is! Map) return const [];
  final raw = decoded['alerts'];
  if (raw is! List) return const [];
  final out = <WazeAlert>[];
  for (final item in raw) {
    if (item is! Map) continue;
    final loc = item['location'];
    if (loc is! Map) continue;
    final x = loc['x'];
    final y = loc['y'];
    if (x is! num || y is! num) continue;
    final type = item['type'] as String? ?? '';
    final kind = classifyWazeType(type);
    if (kind == WazeKind.other) continue;
    out.add(WazeAlert(
      kind: kind,
      subtype: item['subtype'] as String? ?? '',
      street: item['street'] as String? ?? '',
      longitude: x.toDouble(),
      latitude: y.toDouble(),
    ));
  }
  return out;
}

/// Parse a SABRE fetch-response body (WzSabre / SABRE Plus → host).
List<WazeAlert> parseSabreAlerts(String body) {
  final decoded = jsonDecode(body);
  if (decoded is! Map) return const [];
  final err = decoded['error_message'];
  if (err is String && err.isNotEmpty) {
    throw StateError(err);
  }
  final response = decoded['response'];
  final raw = response is Map ? response['alerts'] : decoded['alerts'];
  if (raw is! List) return const [];
  final out = <WazeAlert>[];
  for (final item in raw) {
    if (item is! Map) continue;
    final lat = item['lat'];
    final lon = item['lon'];
    if (lat is! num || lon is! num) continue;
    final type = item['type'] as String? ?? '';
    final kind = classifyWazeType(type);
    if (kind == WazeKind.other) continue;
    final rawId = item['alert_id'];
    out.add(WazeAlert(
      kind: kind,
      subtype: type,
      street: item['street_name'] as String? ?? item['street'] as String? ?? '',
      latitude: lat.toDouble(),
      longitude: lon.toDouble(),
      id: rawId == null ? null : rawId.toString(),
    ));
  }
  return out;
}

/// Closest in-range report of the highest-priority kind, or null.
WazePick? pickWazeAlert(List<WazeAlert> alerts, GeoFix here) {
  WazePick? best;
  for (final alert in alerts) {
    final km = haversineKm(here, GeoFix(alert.latitude, alert.longitude));
    if (km > kWazeMaxRangeKm) continue;
    final candidate = WazePick(alert, km, formatWazeHud(alert, km, here));
    if (best == null ||
        wazeKindRank(alert.kind) > wazeKindRank(best.alert.kind) ||
        (alert.kind == best.alert.kind && km < best.distanceKm)) {
      best = candidate;
    }
  }
  return best;
}

String formatWazeHud(WazeAlert alert, double km, GeoFix here) {
  final miles = here.isNorthAmerica;
  final dist = miles ? km * 0.621371 : km;
  final unit = miles ? 'mi' : 'km';
  final distText = dist < 0.1 ? '<0.1 $unit' : '${dist.toStringAsFixed(1)} $unit';
  final label = wazeKindLabel(alert.kind);
  var text = '$label $distText';
  final street = sanitizeWazeStreet(alert.street);
  if (street.isNotEmpty && text.length + 1 + street.length <= kWazeHudMaxChars) {
    text = '$text $street';
  }
  return sanitizeWazeHud(text);
}

String sanitizeWazeStreet(String raw) {
  final buf = StringBuffer();
  for (final rune in raw.runes) {
    if (buf.length >= 24) break;
    final ok = (rune >= 0x30 && rune <= 0x39) ||
        (rune >= 0x41 && rune <= 0x5A) ||
        (rune >= 0x61 && rune <= 0x7A) ||
        rune == 0x20 ||
        rune == 0x2D;
    if (ok) buf.writeCharCode(rune);
  }
  return buf.toString().trim();
}

/// Firmware rejects quotes, backslash, and non-printable ASCII.
String sanitizeWazeHud(String raw) {
  final buf = StringBuffer();
  for (final rune in raw.runes) {
    if (buf.length >= kWazeHudMaxChars) break;
    if (rune < 32 || rune > 126) continue;
    if (rune == 0x22 || rune == 0x5C) continue;
    buf.writeCharCode(rune);
  }
  return buf.toString().trim();
}
