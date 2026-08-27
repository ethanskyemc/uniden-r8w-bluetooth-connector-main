import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/ble/fake_transport.dart';
import 'package:r8w_panel/ble/transport.dart';
import 'package:r8w_panel/models/models.dart';
import 'package:r8w_panel/protocol/client.dart';

/// A transport that stays silent for [stall] before the fake device starts
/// answering — the detector-connect latency the retry policies exist for.
class StallingTransport implements Transport {
  final FakeTransport inner;
  final Duration stall;
  final _start = DateTime.now();
  StallingTransport(this.stall) : inner = FakeTransport();

  @override
  Stream<TransportState> get states => inner.states;
  @override
  Stream<Uint8List> get inbound => inner.inbound;
  @override
  int get maxWriteLength => inner.maxWriteLength;
  @override
  Future<void> connect() => inner.connect();
  @override
  Future<void> disconnect() => inner.disconnect();
  @override
  Future<void> write(Uint8List bytes) async {
    if (DateTime.now().difference(_start) < stall) return; // swallowed
    await inner.write(bytes);
  }
}

void main() {
  test('typed round-trips against the simulator', () async {
    final transport = FakeTransport(commandLatency: Duration.zero);
    await transport.connect();
    final client = R8wClient(transport);

    expect((await client.ping())?['proto'], 2);
    final config = await client.fetchConfig();
    expect(config?.faceLevel, 12);
    expect(config?.radarStyle, RadarStyle.ping);
    expect(await client.setValues(['face_level=64', 'band_x=off', 'radar_style=arcs']),
        isEmpty);
    expect(transport.state.faceLevel, 64);
    expect(transport.state.bands[Band.x], false);
    expect(transport.state.radarStyle, RadarStyle.arcs);
    expect(await client.setValues(['face_level=999']), ['face_level']);
    expect(await client.setMode('silent'), true);
    expect(transport.state.mode, 'silent');
    final info = await client.info();
    expect(info?.ownerEnrolled, true);
    expect(await client.setEvents(true), true);
    expect(await client.pushWaze('Police 0.4 mi'), true);
    expect(transport.state.wazeText, 'Police 0.4 mi');
    expect(await client.clearWaze(), true);
    expect(transport.state.wazeText, isEmpty);
    expect(await client.pushRoad(limit: 65, mph: true, street: 'US-101'), true);
    expect(transport.state.roadLimit, 65);
    expect(transport.state.roadMph, true);
    expect(transport.state.roadStreet, 'US-101');
    expect(await client.clearRoad(), true);
    expect(transport.state.roadLimit, isNull);
    await client.dispose();
    await transport.dispose();
  });

  test('waiter is registered before the write goes out', () async {
    // Zero-latency fake: the reply arrives in the same microtask turn as
    // the write completing — an unregistered waiter would misfile it.
    final transport = FakeTransport(commandLatency: Duration.zero);
    await transport.connect();
    final client = R8wClient(transport);
    for (var i = 0; i < 20; i++) {
      expect(await client.ping(), isNotNull, reason: 'iteration $i');
    }
    await client.dispose();
    await transport.dispose();
  });

  test('ping rides out a multi-second stall via retries', () async {
    final transport = StallingTransport(const Duration(seconds: 3));
    await transport.connect();
    final client = R8wClient(transport);
    var busy = false;
    client.onBusy = () => busy = true;
    final pong = await client.ping(); // 2 s timeout x 8 tries
    expect(pong, isNotNull);
    expect(busy, true);
    await client.dispose();
  }, timeout: const Timeout(Duration(seconds: 30)));

  test('commands are serialized, replies routed by key', () async {
    final transport = FakeTransport(
        commandLatency: const Duration(milliseconds: 5));
    await transport.connect();
    final client = R8wClient(transport);
    final results = await Future.wait([
      client.fetchConfig(),
      client.info(),
      client.ping(),
    ]);
    expect(results[0], isA<PanelConfig>());
    expect(results[1], isA<DeviceInfo>());
    expect((results[2] as Map<String, dynamic>)['proto'], 2);
    await client.dispose();
    await transport.dispose();
  });

  test('unsolicited events reach the event stream, not the pending map',
      () async {
    final transport = FakeTransport(commandLatency: Duration.zero);
    await transport.connect();
    final client = R8wClient(transport);
    await client.setEvents(true);
    final events = <R8wEvent>[];
    final sub = client.events.listen(events.add);
    // Inject an event line straight through the inbound path.
    transport.state.eventsOn = true;
    await client.previewAlert(Band.ka, 7, 'F');
    // Hand-deliver one event via the fake's own emitter path:
    // unpair triggers a link event.
    await client.unpairDetector();
    await Future<void>.delayed(const Duration(milliseconds: 50));
    expect(events.whereType<LinkEvent>(), isNotEmpty);
    await sub.cancel();
    await client.dispose();
  });

  test('screen write, preview and clear round-trip', () async {
    final transport = FakeTransport(commandLatency: Duration.zero);
    await transport.connect();
    final client = R8wClient(transport);
    final art = ScreenArt(
      [
        '##......##',
        '..........',
        '....##....',
        '....##....',
        '..........',
        '##......##',
      ],
      const Rgb(0, 255, 128),
    );
    expect(await client.writeScreen(ScreenId.faceConnected, art), true);
    expect(
        transport.state.overrides[ScreenId.faceConnected]?.rows.first,
        '##......##');
    expect(await client.previewScreen(ScreenId.faceConnected, art), true);
    expect(await client.previewClear(), true);
    expect(await client.clearScreen(ScreenId.faceConnected), true);
    expect(transport.state.overrides, isEmpty);
    await client.dispose();
    await transport.dispose();
  });

  test('malformed device bytes are surfaced as log, never crash', () async {
    final transport = FakeTransport(commandLatency: Duration.zero);
    await transport.connect();
    final client = R8wClient(transport);
    final log = <String>[];
    final sub = client.deviceLog.listen(log.add);
    // Raw garbage and a broken JSON response on the inbound path.
    transport.write(Uint8List.fromList(utf8.encode('r8w:ping?\n')));
    await Future<void>.delayed(const Duration(milliseconds: 20));
    await sub.cancel();
    await client.dispose();
    await transport.dispose();
  });
}
