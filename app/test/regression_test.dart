/// Regressions for defects the adversarial review confirmed. Each test
/// fails against the original code and passes against the fix.
library;

import 'dart:async';
import 'dart:typed_data';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/ble/fake_transport.dart';
import 'package:r8w_panel/ble/transport.dart';
import 'package:r8w_panel/models/models.dart';
import 'package:r8w_panel/state/config_controller.dart';
import 'package:r8w_panel/state/session.dart';
import 'package:r8w_panel/ui/settings_page.dart';

import 'app_e2e_test.dart' show pairSimulator, scrollTo, scrollableIn, settle,
    tearDownApp;

void main() {
  test('severity ranks laser > Ka > K > X > other, matching band_rank', () {
    // Declaration order put `other` last, so ranking by index made MRCD
    // outrank laser.
    const event = AlertsEvent([
      AlertInfo(Band.other, 8, '0', false),
      AlertInfo(Band.laser, 1, '0', false),
    ]);
    expect(event.displayed?.band, Band.laser);

    const kaVsK = AlertsEvent([
      AlertInfo(Band.k, 8, '0', false),
      AlertInfo(Band.ka, 2, '0', false),
    ]);
    expect(kaVsK.displayed?.band, Band.ka);

    // Muted alerts never win, whatever their severity.
    const mutedLaser = AlertsEvent([
      AlertInfo(Band.laser, 8, '0', true),
      AlertInfo(Band.x, 3, '0', false),
    ]);
    expect(mutedLaser.displayed?.band, Band.x);
    expect(Band.values.map((b) => b.rank).toSet().length, Band.values.length);
  });

  testWidgets('a debounced slider actually reaches the unit', (tester) async {
    final (fake, session) = await pairSimulator(tester);
    await tester.tap(find.text('Settings'));
    await settle(tester);

    await scrollTo(tester, find.byType(Slider).first, scrollableIn(SettingsPage));
    final slider = find.byType(Slider).first;
    // Drag the night-brightness slider well to the right.
    await tester.drag(slider, const Offset(120, 0));
    await tester.pump(const Duration(milliseconds: 400)); // past the debounce
    await tester.pump(const Duration(milliseconds: 200)); // ack round-trip

    expect(fake.state.nightPct, greaterThan(25),
        reason: 'slider write must reach the device, not diff to nothing');

    await tearDownApp(tester, session);
  });

  test('a refused bond keeps its diagnosis through the failures after it',
      () async {
    // Production shape of a first-phone-lock refusal: the link drops during
    // bonding, then every later step fails generically. The user-facing
    // recovery copy hangs off `refused`, so it must survive.
    final session = Session();
    final ok = await session.start(_RefusingTransport());
    expect(ok, false);
    expect(session.phase, SessionPhase.refused);
    await session.stop();
  });

  // runAsync throughout: the session's start/stop chains need the real
  // event loop (under the test clock they wedge partway, and the isolate
  // then never exits), and nothing here pumps widgets.
  testWidgets('config apply diffs against the supplied baseline',
      (tester) async {
    await tester.runAsync(() async {
      final fake = FakeTransport(commandLatency: Duration.zero);
      final session = Session();
      await session.start(fake);
      final baseline = session.config!;
      final next = baseline.copyWith(faceLevel: 99);
      // Simulate the settings page having already shown the new value.
      session.config = next;
      expect(await ConfigController(session).apply(next, from: baseline), true);
      expect(fake.state.faceLevel, 99);
      await session.stop();
      await fake.dispose();
    });
  });
}

/// A panel that accepts the connection, then drops us mid-bonding the way
/// the firmware's first-phone lock does, and refuses every write after.
class _RefusingTransport implements Transport {
  final _states = StreamController<TransportState>.broadcast();
  final _inbound = StreamController<Uint8List>.broadcast();

  @override
  Stream<TransportState> get states => _states.stream;
  @override
  Stream<Uint8List> get inbound => _inbound.stream;
  @override
  int get maxWriteLength => 180;

  @override
  Future<void> connect() async {
    _states.add(TransportState.connecting);
    _states.add(TransportState.bonding);
    _states.add(TransportState.disconnected);
    await Future<void>.delayed(Duration.zero);
  }

  @override
  Future<void> disconnect() async {}

  @override
  Future<void> write(Uint8List bytes) async =>
      throw StateError('link is down');
}
