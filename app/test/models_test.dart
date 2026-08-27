import 'dart:convert';

import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/models/models.dart';
import 'package:r8w_panel/models/screen_defaults.dart';

void main() {
  test('ScreenArt.validate mirrors the firmware grammar', () {
    expect(ScreenArt.validate(defaultScreenRows[ScreenId.faceConnected]!),
        isNull);
    expect(ScreenArt.validate(List.filled(5, '..........')),
        contains('5'));
    expect(ScreenArt.validate([...List.filled(5, '..........'), '...']),
        contains('columns'));
    final badChar = [...defaultScreenRows[ScreenId.alertK]!];
    badChar[0] = '9.........';
    expect(ScreenArt.validate(badChar), contains("'9'"));
    final zeroChar = [...defaultScreenRows[ScreenId.alertK]!];
    zeroChar[2] = '0.........';
    expect(ScreenArt.validate(zeroChar), contains("'0'"));
  });

  test('every default screen passes its own validation', () {
    for (final id in ScreenId.values) {
      expect(ScreenArt.validate(defaultScreenRows[id]!), isNull,
          reason: id.wire);
    }
  });

  test('config round-trips the firmware default document', () {
    const doc = '{"mode":"normal","face_level":12,"bob_ms":1432,'
        '"green_ms":5000,"k_confirm_ms":500,"quiet_connect":true,'
        '"blip":{"ka":true,"k":true,"ms":80},'
        '"bands":{"x":true,"k":true,"ka":true,"other":true},'
        '"colors":{"x":"003800","k":"402400","ka":"480000",'
        '"laser":"FF0000","other":"282828"},'
        '"faces":{"scanning":"0000FF","connecting":"FFAA00",'
        '"connected_new":"00FF00","connected":"FFFFFF",'
        '"backoff":"FF0000"},"radar":"28DC5A","radar_style":"ping"}';
    final config =
        PanelConfig.fromJson(jsonDecode(doc) as Map<String, dynamic>);
    expect(config.faceLevel, 12);
    expect(config.kConfirmMs, 500);
    expect(config.colors[Band.k], const Rgb(0x40, 0x24, 0x00));
    expect(config.faces[FaceKey.connectedNew], const Rgb(0, 0xFF, 0));
    expect(config.radar, const Rgb(0x28, 0xDC, 0x5A));
    expect(config.radarStyle, RadarStyle.ping);
    expect(config.bands[Band.x], true);
    expect(config.diff(config), isEmpty);
  });

  test('diff emits exactly the changed set= pairs', () {
    const doc = '{"mode":"normal","face_level":12,"bob_ms":1432,'
        '"green_ms":5000,"k_confirm_ms":500,"quiet_connect":true,'
        '"blip":{"ka":true,"k":true,"ms":80},'
        '"bands":{"x":true,"k":true,"ka":true,"other":true},'
        '"colors":{"x":"003800","k":"402400","ka":"480000",'
        '"laser":"FF0000","other":"282828"},'
        '"faces":{"scanning":"0000FF","connecting":"FFAA00",'
        '"connected_new":"00FF00","connected":"FFFFFF",'
        '"backoff":"FF0000"}}';
    final base =
        PanelConfig.fromJson(jsonDecode(doc) as Map<String, dynamic>);
    expect(base.radar, const Rgb(0x28, 0xDC, 0x5A));
    expect(base.radarStyle, RadarStyle.ping);
    final next = base.copyWith(
      faceLevel: 64,
      kConfirmMs: 800,
      bands: {...base.bands, Band.x: false},
      colors: {...base.colors, Band.ka: const Rgb(0xFF, 0x20, 0x00)},
      radar: const Rgb(0xFF, 0x00, 0xAA),
      radarStyle: RadarStyle.arcs,
    );
    expect(next.diff(base), [
      'face_level=64',
      'k_confirm_ms=800',
      'band_x=off',
      'color_ka=FF2000',
      'color_radar=FF00AA',
      'radar_style=arcs',
    ]);
  });

  test('event parsing covers link, alerts and clear', () {
    final link = R8wEvent.fromJson({'t': 'link', 'link': 'connected'});
    expect((link as LinkEvent).link, LinkState.connected);

    final alerts = R8wEvent.fromJson({
      't': 'alerts',
      'alerts': [
        {'band': 'KA', 'rssi': 7, 'dir': 'F', 'mute': 1},
        {'band': 'K', 'rssi': 3, 'dir': '0', 'mute': 2},
      ],
    }) as AlertsEvent;
    expect(alerts.alerts.length, 2);
    expect(alerts.alerts[0].band, Band.ka);
    expect(alerts.alerts[1].muted, true);
    // Arbitration: the muted K never displays; Ka wins.
    expect(alerts.displayed?.band, Band.ka);

    expect(R8wEvent.fromJson({'t': 'clear'}), isA<ClearEvent>());
    expect(R8wEvent.fromJson({'t': 'mystery'}), isNull);
  });
}
