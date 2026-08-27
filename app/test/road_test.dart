/// Posted-limit parsing and the OSM → HUD relay.
library;

import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/ble/fake_transport.dart';
import 'package:r8w_panel/protocol/client.dart';
import 'package:r8w_panel/road/osm_offline.dart';
import 'package:r8w_panel/road/osm_speed.dart';
import 'package:r8w_panel/road/road_controller.dart';
import 'package:r8w_panel/waze/waze_models.dart';
import 'package:shared_preferences/shared_preferences.dart';

const _sf = GeoFix(37.7749, -122.4194);

void main() {
  test('OSM maxspeed parses mph, km/h, and bare numbers', () {
    expect(parseOsmMaxspeed('65 mph', mphRegion: true)?.label, '65 mph');
    expect(parseOsmMaxspeed('100', mphRegion: false)?.label, '100 kph');
    expect(parseOsmMaxspeed('50 km/h', mphRegion: true)?.label, '50 kph');
    expect(parseOsmMaxspeed('US:urban', mphRegion: true), isNull);
    expect(parseOsmMaxspeed('signals', mphRegion: true), isNull);
    expect(parseOsmMaxspeed('130', mphRegion: false), isNull);
    expect(sanitizeRoadStreet('US-101 / Oak St!'), 'US-101 / Oak St');
  });

  test('closest Overpass way wins', () {
    const body = '''
    {"elements":[
      {"type":"way","tags":{"maxspeed":"25 mph","name":"Side St"},
       "center":{"lat":37.7800,"lon":-122.4194}},
      {"type":"way","tags":{"maxspeed":"65 mph","name":"US-101"},
       "center":{"lat":37.7750,"lon":-122.4194}}
    ]}
    ''';
    final pick = pickPostedLimit(body, _sf, mphRegion: true);
    expect(pick, isNotNull);
    expect(pick!.limit, 65);
    expect(pick.mph, isTrue);
    expect(pick.source, 'US-101');
  });

  test('polyline snap prefers the road the fix is on', () {
    const highway = GeoFix(34.05, -118.40);
    const body = '''
    {"elements":[
      {"type":"way","tags":{"maxspeed":"35 mph","name":"Side St"},
       "geometry":[{"lat":34.06,"lon":-118.40},{"lat":34.07,"lon":-118.40}]},
      {"type":"way","tags":{"maxspeed":"65 mph","name":"I-10"},
       "geometry":[{"lat":34.05,"lon":-118.41},{"lat":34.05,"lon":-118.39}]}
    ]}
    ''';
    final pick = pickPostedLimit(body, highway, mphRegion: true);
    expect(pick?.source, 'I-10');
    expect(pick?.limit, 65);
  });

  test('offline tiles cover Los Angeles and snap without HTTP', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    SharedPreferences.setMockInitialValues({});
    final dir = await Directory.systemTemp.createTemp('r8w-osm');
    addTearDown(() => dir.delete(recursive: true));

    expect(tilesCovering(kLosAngelesRegion), isNotEmpty);
    expect(tilesCovering(kLosAngelesRegion).length, lessThan(50));

    const here = GeoFix(34.05, -118.40);
    const overpass = '''
    {"elements":[{"type":"way","tags":{"maxspeed":"65 mph","name":"I-10"},
      "geometry":[{"lat":34.05,"lon":-118.41},{"lat":34.05,"lon":-118.39}]}]}
    ''';
    expect(cachedWaysFromOverpass(overpass, mphRegion: true), isNotEmpty);
    var httpHits = 0;
    final store = OsmOfflineStore(
      dir,
      get: (_) async {
        httpHits++;
        return overpass;
      },
      pauseBetweenTiles: Duration.zero,
    );
    await store.downloadRegion(
      const OsmRegion('Test', 34.00, -118.50, 34.10, -118.30),
    );
    expect(store.hasMap, isTrue);
    expect(store.wayCount, greaterThan(0));
    expect(httpHits, greaterThan(0));
    final hitsAfterDownload = httpHits;

    final found = await store.lookup(here);
    expect(found?.source, 'I-10');
    expect(found?.limit, 65);
    expect(httpHits, hitsAfterDownload);

    final transport = FakeTransport(commandLatency: Duration.zero);
    await transport.connect();
    final client = R8wClient(transport);
    final ctl = RoadController(
      lookup: OsmSpeedLookup(get: (_) async => throw StateError('online')),
      store: store,
      readLocation: () async => here,
      pollEvery: const Duration(hours: 1),
    );
    ctl.bindClient(client);
    await ctl.refresh();
    expect(transport.state.roadLimit, 65);
    expect(transport.state.roadStreet, 'I-10');
    expect(ctl.status, contains('offline'));

    ctl.dispose();
    await client.dispose();
    await transport.dispose();
  });

  test('controller pushes a posted limit and clears when OSM is empty', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    SharedPreferences.setMockInitialValues({});

    final transport = FakeTransport(commandLatency: Duration.zero);
    await transport.connect();
    final client = R8wClient(transport);

    var here = _sf;
    var body = '''
    {"elements":[{"type":"way","tags":{"maxspeed":"65 mph","name":"US-101"},
      "center":{"lat":37.7750,"lon":-122.4194}}]}
    ''';
    final ctl = RoadController(
      lookup: OsmSpeedLookup(get: (_) async => body),
      readLocation: () async => here,
      pollEvery: const Duration(hours: 1),
    );
    ctl.bindClient(client);
    await ctl.refresh();
    expect(transport.state.roadLimit, 65);
    expect(transport.state.roadMph, isTrue);
    expect(transport.state.roadStreet, 'US-101');
    expect(ctl.lastLimit?.label, '65 mph');

    body = '{"elements":[]}';
    here = const GeoFix(37.7900, -122.4194);
    await ctl.refresh();
    expect(transport.state.roadLimit, isNull);

    ctl.dispose();
    await client.dispose();
    await transport.dispose();
  });

  test('offline download retries 429 and resumes saved tiles', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    final dir = await Directory.systemTemp.createTemp('r8w-osm-retry');
    addTearDown(() => dir.delete(recursive: true));

    const overpass = '''
    {"elements":[{"type":"way","tags":{"maxspeed":"65 mph","name":"I-10"},
      "geometry":[{"lat":34.05,"lon":-118.41},{"lat":34.05,"lon":-118.39}]}]}
    ''';
    var hits = 0;
    final store = OsmOfflineStore(
      dir,
      pauseBetweenTiles: Duration.zero,
      get: (_) async {
        hits++;
        if (hits < 3) {
          throw const HttpException('Overpass HTTP 429');
        }
        return overpass;
      },
    );
    const region = OsmRegion('Test', 34.00, -118.50, 34.10, -118.30);
    await store.downloadRegion(region);
    expect(hits, 3);
    expect(store.hasMap, isTrue);

    var extraHits = 0;
    final resume = OsmOfflineStore(
      dir,
      pauseBetweenTiles: Duration.zero,
      get: (_) async {
        extraHits++;
        throw const HttpException('Overpass HTTP 503');
      },
    );
    await resume.downloadRegion(region);
    expect(extraHits, 0);
    expect(resume.wayCount, greaterThan(0));
    expect(await resume.lookup(const GeoFix(34.05, -118.40)), isNotNull);
  });

  test('Overpass remarks and 429s are retryable', () {
    expect(
        overpassRemarkFailed(
            '{"remark":"runtime error: Query timed out in step 1"}'),
        isTrue);
    expect(overpassRemarkFailed('{"elements":[]}'), isFalse);
    expect(overpassErrorRetryable(const HttpException('Overpass HTTP 429')),
        isTrue);
    expect(overpassShouldSplit(const HttpException('Overpass HTTP 429')),
        isFalse);
    expect(overpassShouldSplit(HttpException('Overpass query timed out')),
        isTrue);
    expect(friendlyOverpassError(const HttpException('Overpass HTTP 429')),
        contains('HTTP 429'));
  });
}
