/// Posted speed limit from OpenStreetMap around the phone's GPS fix.
///
/// SABRE / WzSabre only carry a `speed_limit` on some *alerts* (mobile
/// cameras). The HUD plate is the road you are on, which OSM tags as
/// `maxspeed`. The board has no GNSS, so the companion app looks this up
/// and pushes `r8w:road=65:mph`.
library;

import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math' as math;

import '../waze/waze_models.dart';

class PostedLimit {
  final int limit;
  final bool mph;
  final String source;
  const PostedLimit(this.limit, {required this.mph, this.source = ''});

  String get unit => mph ? 'mph' : 'kph';
  String get label => '$limit $unit';
}

/// Firmware `road_street` cap (NUL-terminated 32-byte buffer).
const int kRoadStreetMaxChars = 31;

/// Printable name for the HUD; matches firmware's allowed set.
String sanitizeRoadStreet(String raw) {
  final buf = StringBuffer();
  for (final rune in raw.runes) {
    if (buf.length >= kRoadStreetMaxChars) break;
    final ok = (rune >= 0x30 && rune <= 0x39) ||
        (rune >= 0x41 && rune <= 0x5A) ||
        (rune >= 0x61 && rune <= 0x7A) ||
        rune == 0x20 ||
        rune == 0x2D ||
        rune == 0x2E ||
        rune == 0x2F ||
        rune == 0x26 ||
        rune == 0x27;
    if (ok) buf.writeCharCode(rune);
  }
  return buf.toString().trim();
}

typedef OsmHttpGet = Future<String> Function(Uri uri);

class OsmSpeedLookup {
  final OsmHttpGet get;
  OsmSpeedLookup({OsmHttpGet? get}) : get = get ?? osmHttpGet;

  /// ~35 m is one lane-group; retry at 80 m if the first box is empty.
  Future<PostedLimit?> lookup(GeoFix here) async {
    final mphRegion = here.isNorthAmerica;
    for (final radiusM in const [35.0, 80.0]) {
      final picked = pickPostedLimit(
        await get(overpassUri(here, radiusM: radiusM)),
        here,
        mphRegion: mphRegion,
      );
      if (picked != null) return picked;
    }
    return null;
  }
}

Uri overpassUri(GeoFix here, {double radiusM = 35}) {
  final q = '[out:json][timeout:8];'
      'way(around:${radiusM.toStringAsFixed(1)},'
      '${here.latitude.toStringAsFixed(6)},'
      '${here.longitude.toStringAsFixed(6)})'
      '[highway][maxspeed];'
      'out tags center 12;';
  return Uri.https('overpass-api.de', '/api/interpreter', {'data': q});
}

/// Driving highways only — footways/paths blow up a 0.25° LA tile.
const String kOverpassHighwayFilter =
    r'[highway~"^(motorway|motorway_link|trunk|trunk_link|primary|'
    r'primary_link|secondary|secondary_link|tertiary|tertiary_link|'
    r'unclassified|residential|living_street|service)$"]';

const List<String> kOverpassHosts = [
  'overpass-api.de',
  'overpass.private.coffee',
  'overpass-api.openstreetmap.fr',
];

const String kOverpassUserAgent =
    'r8w-panel/0.1 (Uniden HUD companion; OSM maxspeed lookup)';

/// Full geometry for one bbox tile. Timeout is long because a 0.25° LA
/// cell can be a few thousand highway ways.
Uri overpassBboxUri(double south, double west, double north, double east,
    {String host = 'overpass-api.de'}) {
  final q = '[out:json][timeout:55];'
      'way(${south.toStringAsFixed(5)},${west.toStringAsFixed(5)},'
      '${north.toStringAsFixed(5)},${east.toStringAsFixed(5)})'
      '$kOverpassHighwayFilter[maxspeed];'
      'out tags geom qt;';
  return Uri.https(host, '/api/interpreter', {'data': q});
}

Uri overpassUriOnHost(Uri uri, String host) => Uri(
      scheme: 'https',
      host: host,
      path: uri.path.isEmpty ? '/api/interpreter' : uri.path,
      queryParameters:
          uri.queryParameters.isEmpty ? null : uri.queryParameters,
    );

bool overpassRemarkFailed(String body) {
  try {
    final decoded = jsonDecode(body);
    if (decoded is! Map) return true;
    final remark = decoded['remark']?.toString().toLowerCase() ?? '';
    if (remark.isEmpty) return false;
    return remark.contains('error') ||
        remark.contains('timed out') ||
        remark.contains('timeout') ||
        remark.contains('too many');
  } catch (_) {
    return true;
  }
}

void ensureOverpassOk(String body) {
  if (overpassRemarkFailed(body)) {
    throw HttpException('Overpass query timed out');
  }
}

bool overpassErrorRetryable(Object error) {
  if (error is TimeoutException) return true;
  if (error is SocketException) return true;
  if (error is HandshakeException) return true;
  if (error is TlsException) return true;
  final s = error.toString().toLowerCase();
  if (s.contains('timed out') || s.contains('timeout')) return true;
  if (s.contains('connection')) return true;
  final code = _httpStatus(error);
  return code == 429 ||
      code == 502 ||
      code == 503 ||
      code == 504 ||
      code == 509;
}

bool overpassShouldSplit(Object error) {
  final code = _httpStatus(error);
  if (code == 429) return false;
  final s = error.toString().toLowerCase();
  return s.contains('timed out') ||
      s.contains('timeout') ||
      s.contains('maxsize') ||
      code == 504 ||
      code == 509;
}

int? _httpStatus(Object error) {
  final match = RegExp(r'HTTP (\d{3})').firstMatch(error.toString());
  return match == null ? null : int.tryParse(match.group(1)!);
}

String friendlyOverpassError(Object error) {
  final code = _httpStatus(error);
  if (code == 429 || code == 503 || code == 504) {
    return 'Overpass is busy (HTTP $code). Tiles already saved are kept — '
        'wait a bit and tap download again.';
  }
  final s = error.toString().toLowerCase();
  if (s.contains('timed out') || s.contains('timeout')) {
    return 'Overpass timed out on a dense tile. Retry — the download '
        'resumes where it left off.';
  }
  if (s.contains('socket') || s.contains('connection')) {
    return 'Lost the connection to Overpass. Retry — saved tiles are kept.';
  }
  return 'Download failed. Overpass may be busy — try again.';
}

/// Closest way with a parseable `maxspeed` (or `maxspeed:forward`).
PostedLimit? pickPostedLimit(String body, GeoFix here,
    {required bool mphRegion}) {
  final decoded = jsonDecode(body);
  if (decoded is! Map) return null;
  final elements = decoded['elements'];
  if (elements is! List) return null;
  PostedLimit? best;
  var bestKm = double.infinity;
  for (final item in elements) {
    if (item is! Map) continue;
    final tags = item['tags'];
    if (tags is! Map) continue;
    final raw = (tags['maxspeed'] ?? tags['maxspeed:forward'])?.toString();
    if (raw == null) continue;
    final limit = parseOsmMaxspeed(raw, mphRegion: mphRegion);
    if (limit == null) continue;
    final km = wayDistanceKm(item, here);
    if (km < bestKm) {
      bestKm = km;
      final name = tags['name']?.toString() ?? tags['ref']?.toString() ?? '';
      best = PostedLimit(limit.limit, mph: limit.mph, source: name);
    }
  }
  return best;
}

/// OSM `maxspeed` is a free-form string. Numeric + unit only; skip
/// country defaults (`US:urban`) rather than guess wrongly.
PostedLimit? parseOsmMaxspeed(String raw, {required bool mphRegion}) {
  final s = raw.trim().toLowerCase();
  if (s.isEmpty) return null;
  if (s == 'none' ||
      s == 'signals' ||
      s == 'walk' ||
      s == 'variable' ||
      s == 'unposted') {
    return null;
  }
  if (s.contains(':') && !s.contains('mph') && !s.contains('km')) {
    return null;
  }
  final match = RegExp(r'(\d+(?:\.\d+)?)').firstMatch(s);
  if (match == null) return null;
  final n = double.parse(match.group(1)!).round();
  if (n <= 0 || n > 120) return null;
  final asMph = s.contains('mph');
  final asKph =
      s.contains('km/h') || s.contains('kmh') || s.contains('kph');
  if (asMph) return PostedLimit(n, mph: true);
  if (asKph) return PostedLimit(n, mph: false);
  return PostedLimit(n, mph: mphRegion);
}

/// Distance to a way: polyline if Overpass sent `geometry`, else `center`.
double wayDistanceKm(Map<dynamic, dynamic> item, GeoFix here) {
  final geom = item['geometry'];
  if (geom is List && geom.length >= 2) {
    final pts = <GeoFix>[];
    for (final n in geom) {
      if (n is! Map) continue;
      final lat = n['lat'];
      final lon = n['lon'];
      if (lat is num && lon is num) {
        pts.add(GeoFix(lat.toDouble(), lon.toDouble()));
      }
    }
    if (pts.length >= 2) return nearestMetersToPolyline(here, pts) / 1000;
  }
  final center = item['center'];
  if (center is Map && center['lat'] is num && center['lon'] is num) {
    return haversineKm(
      here,
      GeoFix((center['lat'] as num).toDouble(),
          (center['lon'] as num).toDouble()),
    );
  }
  return double.infinity;
}

/// Equirectangular point-to-segment, in meters. Fine for <1 km snaps.
double nearestMetersToPolyline(GeoFix p, List<GeoFix> pts) {
  if (pts.isEmpty) return double.infinity;
  if (pts.length == 1) return metersBetween(p, pts.first);
  var best = double.infinity;
  for (var i = 0; i < pts.length - 1; i++) {
    final d = _metersToSegment(p, pts[i], pts[i + 1]);
    if (d < best) best = d;
  }
  return best;
}

double _metersToSegment(GeoFix p, GeoFix a, GeoFix b) {
  const mPerDeg = 111320.0;
  final cos = _cosLat(p.latitude);
  final ax = (a.longitude - p.longitude) * mPerDeg * cos;
  final ay = (a.latitude - p.latitude) * mPerDeg;
  final bx = (b.longitude - p.longitude) * mPerDeg * cos;
  final by = (b.latitude - p.latitude) * mPerDeg;
  final dx = bx - ax;
  final dy = by - ay;
  final len2 = dx * dx + dy * dy;
  var t = 0.0;
  if (len2 > 1) {
    t = ((-ax) * dx + (-ay) * dy) / len2;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
  }
  final x = ax + dx * t;
  final y = ay + dy * t;
  return math.sqrt(x * x + y * y);
}

double _cosLat(double lat) {
  final c = math.cos(lat * math.pi / 180.0);
  return c.abs() < 0.05 ? 0.05 : c;
}

Future<String> osmHttpGet(Uri uri,
    {Duration timeout = const Duration(seconds: 10),
    int maxAttempts = 2}) async {
  Object? last;
  for (var attempt = 0; attempt < maxAttempts; attempt++) {
    var attemptUri = uri;
    if (attempt > 0 && uri.queryParameters.containsKey('data')) {
      attemptUri = overpassUriOnHost(
          uri, kOverpassHosts[attempt % kOverpassHosts.length]);
    }
    try {
      return await osmHttpGetOnce(attemptUri, timeout: timeout);
    } catch (error) {
      last = error;
      if (attempt + 1 >= maxAttempts || !overpassErrorRetryable(error)) {
        rethrow;
      }
      await Future<void>.delayed(Duration(seconds: 2 + attempt * 3));
    }
  }
  throw last!;
}

/// POST the Overpass QL. GET with `data=` in the URL is what the public
/// instance rate-limits first, and a 0.25° geom query is too big for some
/// proxies.
Future<String> osmHttpGetOnce(Uri uri, {required Duration timeout}) async {
  final client = HttpClient();
  client.userAgent = kOverpassUserAgent;
  client.connectionTimeout = const Duration(seconds: 15);
  try {
    final data = uri.queryParameters['data'];
    final HttpClientRequest request;
    if (data != null && data.isNotEmpty) {
      final postUri = Uri(
        scheme: uri.scheme.isEmpty ? 'https' : uri.scheme,
        host: uri.host,
        path: uri.path,
      );
      request = await client.postUrl(postUri).timeout(timeout);
      request.headers.set(HttpHeaders.userAgentHeader, kOverpassUserAgent);
      request.headers.set(HttpHeaders.acceptHeader, 'application/json');
      request.headers.contentType =
          ContentType('text', 'plain', charset: 'utf-8');
      request.write(data);
    } else {
      request = await client.getUrl(uri).timeout(timeout);
      request.headers.set(HttpHeaders.acceptHeader, 'application/json');
    }
    final response = await request.close().timeout(timeout);
    final body = await utf8.decodeStream(response).timeout(timeout);
    if (response.statusCode < 200 || response.statusCode >= 300) {
      throw HttpException('Overpass HTTP ${response.statusCode}', uri: uri);
    }
    ensureOverpassOk(body);
    return body;
  } finally {
    client.close(force: true);
  }
}

double metersBetween(GeoFix a, GeoFix b) => haversineKm(a, b) * 1000;
