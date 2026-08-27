/// Conformance against the real firmware: replays the golden transcript the
/// host e2e harness recorded (tools/host-e2e/transcript.golden — actual
/// panel_protocol.cpp response bytes) through the app's codec and models.
/// If either side changes its wire format, this is the test that breaks.
library;

import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/models/models.dart';
import 'package:r8w_panel/protocol/line_codec.dart';

void main() {
  final file = File('../tools/host-e2e/transcript.golden');

  test('golden transcript exists (run tools/host-e2e/run.sh to refresh)', () {
    expect(file.existsSync(), true);
  });

  test('every firmware response parses through the codec and models', () {
    final content = file.readAsStringSync();
    final responses = <R8wResponse>[];
    final framer = LineFramer((line) {
      if (line.startsWith('> ')) return; // request marker
      final parsed = R8wLine.parse(line);
      if (parsed is R8wResponse) responses.add(parsed);
    });
    // Feed in awkward 7-byte chunks to exercise reassembly on real bytes.
    final bytes = utf8.encode(content);
    for (var i = 0; i < bytes.length; i += 7) {
      framer.add(Uint8List.fromList(
          bytes.sublist(i, (i + 7).clamp(0, bytes.length))));
    }

    expect(responses, isNotEmpty);
    final byKey = <String, List<Map<String, dynamic>>>{};
    for (final r in responses) {
      byKey.putIfAbsent(r.key, () => []).add(r.json);
    }

    // The full command surface appears in the transcript.
    for (final key in [
      'pong',
      'info',
      'link',
      'config',
      'set-ack',
      'mode-ack',
      'screen-ack',
      'preview-ack',
      'events-ack',
      'unpair-ack',
      'phone-window-ack',
      'clock-ack',
      'evt',
      'err',
    ]) {
      expect(byKey, contains(key), reason: 'no $key in transcript');
    }

    // Typed models accept the real documents.
    expect((byKey['pong']!.first['proto'] as num).toInt(), 2);
    final info = DeviceInfo.fromJson(byKey['info']!.first);
    expect(info.proto, 2);
    expect(info.detectorModel, 'R8');
    final config = PanelConfig.fromJson(byKey['config']!.first);
    expect(config.faceLevel, greaterThan(0));
    expect(config.nightPct, inInclusiveRange(1, 100));
    expect(config.radarStyle, isA<RadarStyle>());
    // The clock acks carry the unit's day/night verdict.
    for (final ack in byKey['clock-ack']!) {
      final clock = ClockAck.fromJson(ack);
      expect(clock.night, isA<bool>());
    }
    for (final evt in byKey['evt']!) {
      expect(R8wEvent.fromJson(evt), isNotNull);
    }
    // Acks carry ok:true; errs carry a message.
    for (final ack in byKey['set-ack']!) {
      expect(ack['ok'], true);
    }
    for (final err in byKey['err']!) {
      expect(err['error'], isA<String>());
    }
  });
}
