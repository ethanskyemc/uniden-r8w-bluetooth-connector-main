/// Phone-side OSM highway cache for posted limits when Overpass is unreachable.
///
/// Tiles are 0.25° (~28 km). A region download (Los Angeles, or a box around
/// the current fix) pulls Overpass `out geom` per tile and stores a compact
/// polyline + maxspeed list. Lookup snaps GPS to the nearest cached way
/// within 80 m — no GNSS on the board; the Pixel still supplies the fix.
library;

import 'dart:convert';
import 'dart:io';

import '../waze/waze_models.dart';
import 'osm_speed.dart';

/// Ventura/Malibu → Ontario, Long Beach → Santa Clarita.
const kLosAngelesRegion = OsmRegion(
  'Los Angeles',
  33.50,
  -118.95,
  34.85,
  -117.65,
);

const double kOsmTileDeg = 0.25;
const double kOsmSnapMeters = 80;

class OsmRegion {
  final String name;
  final double south;
  final double west;
  final double north;
  final double east;
  const OsmRegion(this.name, this.south, this.west, this.north, this.east);
}

class OsmTileId {
  final int latIndex;
  final int lonIndex;
  const OsmTileId(this.latIndex, this.lonIndex);

  String get key => '${latIndex}_$lonIndex';

  double get south => latIndex * kOsmTileDeg - 90;
  double get north => south + kOsmTileDeg;
  double get west => lonIndex * kOsmTileDeg - 180;
  double get east => west + kOsmTileDeg;

  static OsmTileId containing(GeoFix fix) => OsmTileId(
        ((fix.latitude + 90) / kOsmTileDeg).floor(),
        ((fix.longitude + 180) / kOsmTileDeg).floor(),
      );

  @override
  bool operator ==(Object other) =>
      other is OsmTileId &&
      other.latIndex == latIndex &&
      other.lonIndex == lonIndex;

  @override
  int get hashCode => Object.hash(latIndex, lonIndex);
}

class OsmCachedWay {
  final String name;
  final int limit;
  final bool mph;
  final List<GeoFix> points;
  const OsmCachedWay({
    required this.name,
    required this.limit,
    required this.mph,
    required this.points,
  });

  PostedLimit get posted => PostedLimit(limit, mph: mph, source: name);
}

class OsmDownloadProgress {
  final int done;
  final int total;
  final String label;
  const OsmDownloadProgress(this.done, this.total, this.label);
  double get fraction => total == 0 ? 0 : done / total;
}

List<OsmTileId> tilesCovering(OsmRegion region) {
  final sw = OsmTileId.containing(GeoFix(region.south + 1e-6, region.west + 1e-6));
  final ne = OsmTileId.containing(GeoFix(region.north - 1e-6, region.east - 1e-6));
  final out = <OsmTileId>[];
  for (var lat = sw.latIndex; lat <= ne.latIndex; lat++) {
    for (var lon = sw.lonIndex; lon <= ne.lonIndex; lon++) {
      out.add(OsmTileId(lat, lon));
    }
  }
  return out;
}

/// ~45 km box around [here], snapped to the tile grid.
OsmRegion regionAround(GeoFix here, {double padDeg = 0.4}) => OsmRegion(
      'This area',
      here.latitude - padDeg,
      here.longitude - padDeg,
      here.latitude + padDeg,
      here.longitude + padDeg,
    );

List<OsmCachedWay> cachedWaysFromOverpass(String body, {required bool mphRegion}) {
  final decoded = jsonDecode(body);
  if (decoded is! Map) return const [];
  final elements = decoded['elements'];
  if (elements is! List) return const [];
  final out = <OsmCachedWay>[];
  for (final item in elements) {
    if (item is! Map) continue;
    final tags = item['tags'];
    if (tags is! Map) continue;
    final raw = (tags['maxspeed'] ?? tags['maxspeed:forward'])?.toString();
    if (raw == null) continue;
    final limit = parseOsmMaxspeed(raw, mphRegion: mphRegion);
    if (limit == null) continue;
    final geom = item['geometry'];
    if (geom is! List || geom.length < 2) continue;
    final pts = <GeoFix>[];
    for (final n in geom) {
      if (n is! Map) continue;
      final lat = n['lat'];
      final lon = n['lon'];
      if (lat is num && lon is num) {
        pts.add(GeoFix(lat.toDouble(), lon.toDouble()));
      }
    }
    if (pts.length < 2) continue;
    final name = tags['name']?.toString() ?? tags['ref']?.toString() ?? '';
    out.add(OsmCachedWay(
      name: name,
      limit: limit.limit,
      mph: limit.mph,
      points: pts,
    ));
  }
  return out;
}

PostedLimit? pickCachedLimit(List<OsmCachedWay> ways, GeoFix here,
    {double maxMeters = kOsmSnapMeters}) {
  OsmCachedWay? best;
  var bestM = maxMeters;
  for (final way in ways) {
    final m = nearestMetersToPolyline(here, way.points);
    if (m <= bestM) {
      bestM = m;
      best = way;
    }
  }
  return best?.posted;
}

class OsmOfflineStore {
  final Directory dir;
  final OsmHttpGet get;
  final Duration pauseBetweenTiles;

  OsmOfflineStore(
    this.dir, {
    OsmHttpGet? get,
    this.pauseBetweenTiles = const Duration(seconds: 2),
    this.maxAttempts = 5,
  }) : get = get ??
            ((uri) => osmHttpGet(uri,
                timeout: const Duration(seconds: 70), maxAttempts: 1));

  final int maxAttempts;

  File _tileFile(OsmTileId id) => File('${dir.path}/t_${id.key}.json');
  File get _indexFile => File('${dir.path}/index.json');

  int tileCount = 0;
  int wayCount = 0;
  String? regionName;
  DateTime? updatedAt;

  Future<void> loadIndex() async {
    if (!await _indexFile.exists()) {
      tileCount = 0;
      wayCount = 0;
      regionName = null;
      updatedAt = null;
      return;
    }
    try {
      final json = jsonDecode(await _indexFile.readAsString()) as Map;
      tileCount = (json['tiles'] as num?)?.toInt() ?? 0;
      wayCount = (json['ways'] as num?)?.toInt() ?? 0;
      regionName = json['region'] as String?;
      final raw = json['updated'] as String?;
      updatedAt = raw == null ? null : DateTime.tryParse(raw);
    } catch (_) {
      tileCount = 0;
      wayCount = 0;
    }
  }

  Future<void> _writeIndex() async {
    await dir.create(recursive: true);
    await _indexFile.writeAsString(jsonEncode({
      'tiles': tileCount,
      'ways': wayCount,
      'region': regionName,
      'updated': (updatedAt ?? DateTime.now()).toIso8601String(),
    }));
  }

  bool get hasMap => tileCount > 0;

  String get statusLine {
    if (!hasMap) return 'No offline map on this phone.';
    final name = regionName ?? 'Offline map';
    final ways = wayCount == 0 ? '$tileCount tiles' : '$wayCount roads';
    return '$name · $ways';
  }

  Future<bool> hasTile(GeoFix here) async =>
      _tileFile(OsmTileId.containing(here)).exists();

  Future<List<OsmCachedWay>> _readTile(OsmTileId id) async {
    final file = _tileFile(id);
    if (!await file.exists()) return const [];
    final json = jsonDecode(await file.readAsString());
    if (json is! Map) return const [];
    final raw = json['ways'];
    if (raw is! List) return const [];
    final out = <OsmCachedWay>[];
    for (final w in raw) {
      if (w is! Map) continue;
      final g = w['g'];
      if (g is! List || g.length < 4) continue;
      final pts = <GeoFix>[];
      for (var i = 0; i + 1 < g.length; i += 2) {
        final lat = g[i];
        final lon = g[i + 1];
        if (lat is num && lon is num) {
          pts.add(GeoFix(lat.toDouble(), lon.toDouble()));
        }
      }
      if (pts.length < 2) continue;
      out.add(OsmCachedWay(
        name: (w['n'] as String?) ?? '',
        limit: (w['l'] as num).toInt(),
        mph: w['m'] != 0,
        points: pts,
      ));
    }
    return out;
  }

  /// Home tile plus neighbors so a way on the seam still snaps.
  Future<PostedLimit?> lookup(GeoFix here) async {
    final home = OsmTileId.containing(here);
    final ids = <OsmTileId>{
      home,
      OsmTileId(home.latIndex - 1, home.lonIndex),
      OsmTileId(home.latIndex + 1, home.lonIndex),
      OsmTileId(home.latIndex, home.lonIndex - 1),
      OsmTileId(home.latIndex, home.lonIndex + 1),
    };
    final ways = <OsmCachedWay>[];
    for (final id in ids) {
      ways.addAll(await _readTile(id));
    }
    if (ways.isEmpty) return null;
    return pickCachedLimit(ways, here);
  }

  Future<void> downloadRegion(
    OsmRegion region, {
    void Function(OsmDownloadProgress progress)? onProgress,
    bool Function()? isCancelled,
  }) async {
    await dir.create(recursive: true);
    final tiles = tilesCovering(region);
    var ways = 0;
    var done = 0;
    for (final tile in tiles) {
      if (isCancelled?.call() == true) return;
      onProgress?.call(OsmDownloadProgress(
          done, tiles.length, '${region.name} ${done + 1}/${tiles.length}'));
      final existing = await _tileFile(tile).exists();
      if (existing) {
        ways += (await _readTile(tile)).length;
        done++;
        continue;
      }
      final mph =
          GeoFix(tile.south + kOsmTileDeg / 2, tile.west + kOsmTileDeg / 2)
              .isNorthAmerica;
      final parsed = await _loadWaysForBbox(
        south: tile.south,
        west: tile.west,
        north: tile.north,
        east: tile.east,
        mph: mph,
        depth: 0,
        fetch: (uri, note) async {
          if (isCancelled?.call() == true) {
            throw StateError('cancelled');
          }
          onProgress?.call(OsmDownloadProgress(
            done,
            tiles.length,
            note == null
                ? '${region.name} ${done + 1}/${tiles.length}'
                : '${region.name} ${done + 1}/${tiles.length} · $note',
          ));
          return _fetchBody(uri, onWaiting: (wait) {
            onProgress?.call(OsmDownloadProgress(
              done,
              tiles.length,
              '${region.name} ${done + 1}/${tiles.length} · $wait',
            ));
          });
        },
      );
      if (isCancelled?.call() == true) return;
      ways += parsed.length;
      await _writeTile(tile, parsed);
      done++;
      if (done < tiles.length && pauseBetweenTiles > Duration.zero) {
        await Future<void>.delayed(pauseBetweenTiles);
      }
    }
    tileCount = tiles.length;
    wayCount = ways;
    regionName = region.name;
    updatedAt = DateTime.now();
    await _writeIndex();
    onProgress?.call(OsmDownloadProgress(done, tiles.length, statusLine));
  }

  Future<void> _writeTile(OsmTileId tile, List<OsmCachedWay> parsed) async {
    await _tileFile(tile).writeAsString(jsonEncode({
      'v': 1,
      'ways': [
        for (final w in parsed)
          {
            'n': w.name,
            'l': w.limit,
            'm': w.mph ? 1 : 0,
            'g': [
              for (final p in w.points) ...[p.latitude, p.longitude],
            ],
          },
      ],
    }));
  }

  Duration _retryWait(int attempt) {
    if (pauseBetweenTiles == Duration.zero) return Duration.zero;
    const sec = [4, 10, 20, 35];
    return Duration(seconds: sec[attempt.clamp(0, sec.length - 1)]);
  }

  Future<String> _fetchBody(
    Uri uri, {
    void Function(String message)? onWaiting,
  }) async {
    Object? last;
    for (var attempt = 0; attempt < maxAttempts; attempt++) {
      final host = kOverpassHosts[attempt % kOverpassHosts.length];
      try {
        final body = await get(overpassUriOnHost(uri, host));
        ensureOverpassOk(body);
        return body;
      } catch (error) {
        last = error;
        if (attempt + 1 >= maxAttempts || !overpassErrorRetryable(error)) {
          rethrow;
        }
        final wait = _retryWait(attempt);
        onWaiting?.call(
            'Overpass busy, retry ${attempt + 2}/$maxAttempts in ${wait.inSeconds}s');
        if (wait > Duration.zero) await Future<void>.delayed(wait);
      }
    }
    throw last!;
  }

  Future<List<OsmCachedWay>> _loadWaysForBbox({
    required double south,
    required double west,
    required double north,
    required double east,
    required bool mph,
    required int depth,
    required Future<String> Function(Uri uri, String? note) fetch,
  }) async {
    try {
      final body = await fetch(
          overpassBboxUri(south, west, north, east),
          depth == 0 ? null : 'splitting dense tile');
      return cachedWaysFromOverpass(body, mphRegion: mph);
    } catch (error) {
      if (depth >= 2 || !overpassShouldSplit(error)) rethrow;
      final midLat = (south + north) / 2;
      final midLon = (west + east) / 2;
      final boxes = <List<double>>[
        [south, west, midLat, midLon],
        [south, midLon, midLat, east],
        [midLat, west, north, midLon],
        [midLat, midLon, north, east],
      ];
      final parts = <OsmCachedWay>[];
      for (final b in boxes) {
        if (pauseBetweenTiles > Duration.zero) {
          await Future<void>.delayed(pauseBetweenTiles);
        }
        parts.addAll(await _loadWaysForBbox(
          south: b[0],
          west: b[1],
          north: b[2],
          east: b[3],
          mph: mph,
          depth: depth + 1,
          fetch: fetch,
        ));
      }
      return parts;
    }
  }

  Future<void> clear() async {
    if (await dir.exists()) {
      await dir.delete(recursive: true);
    }
    tileCount = 0;
    wayCount = 0;
    regionName = null;
    updatedAt = null;
  }
}
