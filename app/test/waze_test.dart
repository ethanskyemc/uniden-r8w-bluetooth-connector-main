/// Parse, rank, and format Waze live-map reports for the HUD strip.
/// The HTTP seam is injected so these never leave the process.
library;

import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/ble/fake_transport.dart';
import 'package:r8w_panel/protocol/client.dart';
import 'package:r8w_panel/waze/waze_controller.dart';
import 'package:r8w_panel/waze/waze_feed.dart';
import 'package:r8w_panel/waze/waze_models.dart';
import 'package:shared_preferences/shared_preferences.dart';

const _sf = GeoFix(37.7749, -122.4194);
const _paris = GeoFix(48.8566, 2.3522);

String _alertsJson(List<Map<String, dynamic>> alerts) =>
    '{"alerts":[${alerts.map(_alertJson).join(",")}]}';

String _alertJson(Map<String, dynamic> a) {
  final type = a['type'];
  final street = a['street'] ?? '';
  final lat = a['lat'];
  final lon = a['lon'];
  return '{"type":"$type","street":"$street","location":{"x":$lon,"y":$lat}}';
}

void main() {
  test('jams and unknown types are ignored', () {
    final alerts = parseWazeAlerts(_alertsJson([
      {'type': 'JAM', 'lat': 37.775, 'lon': -122.419},
      {'type': 'WEATHERHAZARD', 'lat': 37.775, 'lon': -122.419},
    ]));
    expect(alerts, isEmpty);
  });

  test('police outranks a closer camera, and far reports drop out', () {
    final alerts = parseWazeAlerts(_alertsJson([
      {
        'type': 'CAMERA',
        'street': 'Market',
        'lat': 37.7769,
        'lon': -122.4194,
      },
      {
        'type': 'POLICE',
        'street': 'US-101',
        'lat': 37.7789,
        'lon': -122.4194,
      },
      {
        'type': 'ACCIDENT',
        'lat': 37.85,
        'lon': -122.4194,
      },
    ]));
    final pick = pickWazeAlert(alerts, _sf);
    expect(pick, isNotNull);
    expect(pick!.alert.kind, WazeKind.police);
    expect(pick.hudText, startsWith('Police'));
    expect(pick.hudText, contains('mi'));
    expect(pick.hudText, contains('US-101'));
    expect(pick.hudText.length, lessThanOrEqualTo(kWazeHudMaxChars));
  });

  test('Europe uses km; North America uses miles', () {
    final crash = WazeAlert(
      kind: WazeKind.accident,
      latitude: 48.8586,
      longitude: 2.3522,
    );
    final pick = pickWazeAlert([crash], _paris)!;
    expect(pick.hudText, contains('km'));
    expect(pick.hudText, isNot(contains('mi')));

    final cop = WazeAlert(
      kind: WazeKind.police,
      latitude: 37.7769,
      longitude: -122.4194,
    );
    expect(pickWazeAlert([cop], _sf)!.hudText, contains('mi'));
  });

  test('HUD text stays firmware-safe', () {
    expect(sanitizeWazeHud('Police "0.4" mi'), 'Police 0.4 mi');
    expect(sanitizeWazeHud('a' * 80).length, kWazeHudMaxChars);
    expect(sanitizeWazeStreet('US-101 / Oak St!'), 'US-101  Oak St');
  });

  test('SABRE police/camera types map onto the HUD ranking', () {
    final alerts = parseSabreAlerts('''
      {"request_id":"1","error_message":null,"response":{"n_batches":1,"batch_id":0,"alerts":[
        {"type":"POLICE_HIDING","lat":37.7789,"lon":-122.4194,"street_name":"US-101","alert_id":"p1"},
        {"type":"FIXED_CAMERA","lat":37.7769,"lon":-122.4194,"street_name":"Market","alert_id":"c1"}
      ]}}
    ''');
    final pick = pickWazeAlert(alerts, _sf);
    expect(pick, isNotNull);
    expect(pick!.alert.kind, WazeKind.police);
    expect(pick.hudText, contains('US-101'));
    expect(pick.alert.identity, 'p1');
  });

  test('live-map URI picks na vs row from longitude', () {
    final feed = WazeFeed(get: (_) async => '{"alerts":[]}');
    expect(feed.liveMapUri(_sf).queryParameters['env'], 'na');
    expect(feed.liveMapUri(_paris).queryParameters['env'], 'row');
    expect(feed.liveMapUri(_sf).path, '/live-map/api/georss');
    expect(feed.rtserverUri(_sf).path, '/rtserver/web/TGeoRSS');
    expect(feed.rtserverUri(_paris).path, '/row-rtserver/web/TGeoRSS');
  });

  test('feed falls back to TGeoRSS when live-map throws', () async {
    final feed = WazeFeed(get: (uri) async {
      if (uri.path.contains('live-map')) throw Exception('blocked');
      return _alertsJson([
        {
          'type': 'POLICE',
          'street': 'Mission',
          'lat': 37.7769,
          'lon': -122.4194,
        },
      ]);
    });
    final alerts = await feed.fetch(_sf);
    expect(alerts.single.kind, WazeKind.police);
    expect(alerts.single.street, 'Mission');
  });

  test('controller pushes the ranked report and clears when empty', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    SharedPreferences.setMockInitialValues({});

    final transport = FakeTransport(commandLatency: Duration.zero);
    await transport.connect();
    final client = R8wClient(transport);

    var body = _alertsJson([
      {
        'type': 'POLICE',
        'street': 'US-101',
        'lat': 37.7769,
        'lon': -122.4194,
      },
    ]);
    final ctl = WazeController(
      feed: WazeFeed(get: (_) async => body),
      readLocation: () async => _sf,
      pollEvery: const Duration(hours: 1),
    );
    ctl.bindClient(client);
    await ctl.setEnabled(true, persist: false);

    expect(ctl.hudText, startsWith('Police'));
    expect(transport.state.wazeText, startsWith('Police'));
    expect(transport.state.wazeText, contains('US-101'));

    body = '{"alerts":[]}';
    await ctl.refresh();
    expect(ctl.hudText, isNull);
    expect(transport.state.wazeText, isEmpty);

    await ctl.setEnabled(false, persist: false);
    await client.dispose();
    await transport.dispose();
    ctl.dispose();
  });

  test('same report is pushed once, then cleared after the hold', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    SharedPreferences.setMockInitialValues({});

    final transport = FakeTransport(commandLatency: Duration.zero);
    await transport.connect();
    final client = R8wClient(transport);
    const body = '''{"alerts":[{"type":"POLICE","street":"US-101",
      "location":{"x":-122.4194,"y":37.7769}}]}''';
    final ctl = WazeController(
      feed: WazeFeed(get: (_) async => body),
      readLocation: () async => _sf,
      pollEvery: const Duration(hours: 1),
      holdFor: Duration.zero,
    );
    ctl.bindClient(client);
    await ctl.setEnabled(true, persist: false);
    expect(transport.state.wazeText, startsWith('Police'));

    await Future<void>.delayed(Duration.zero);
    expect(transport.state.wazeText, isEmpty);
    expect(ctl.hudText, isNull);

    await ctl.setEnabled(false, persist: false);
    await client.dispose();
    await transport.dispose();
    ctl.dispose();
  });

  test('silenced report can return after it leaves the feed', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    SharedPreferences.setMockInitialValues({});

    final transport = FakeTransport(commandLatency: Duration.zero);
    await transport.connect();
    final client = R8wClient(transport);
    var body = _alertsJson([
      {
        'type': 'POLICE',
        'street': 'US-101',
        'lat': 37.7769,
        'lon': -122.4194,
      },
    ]);
    final ctl = WazeController(
      feed: WazeFeed(get: (_) async => body),
      readLocation: () async => _sf,
      pollEvery: const Duration(hours: 1),
      holdFor: Duration.zero,
    );
    ctl.bindClient(client);
    await ctl.setEnabled(true, persist: false);
    expect(transport.state.wazeText, startsWith('Police'));

    await Future<void>.delayed(Duration.zero);
    expect(transport.state.wazeText, isEmpty);

    body = '{"alerts":[]}';
    await ctl.refresh();

    body = _alertsJson([
      {
        'type': 'POLICE',
        'street': 'US-101',
        'lat': 37.7769,
        'lon': -122.4194,
      },
    ]);
    await ctl.refresh();
    expect(transport.state.wazeText, startsWith('Police'));

    await ctl.setEnabled(false, persist: false);
    await client.dispose();
    await transport.dispose();
    ctl.dispose();
  });
}
