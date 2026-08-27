/// The relay engine's decision rules, driven with a scripted clock — when
/// a sighted advertisement is worth a connect-and-sync, and when it is
/// noise. Mirrors the firmware's manufacturer-data contract: bit says
/// synced, bit says not, or (iOS background) no bits at all.
library;

import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/autodim/auto_dim_engine.dart';

void main() {
  final t0 = DateTime(2026, 8, 13, 8, 0, 0);

  test('a unit advertising "no clock" is synced immediately', () {
    final engine = AutoDimEngine();
    expect(engine.onSighting(t0, false), SyncDecision.sync);
  });

  test('failed attempts back off instead of hammering every advertisement',
      () {
    final engine = AutoDimEngine();
    expect(engine.onSighting(t0, false), SyncDecision.sync);
    // Relay failed (no recordSuccess); sightings keep arriving.
    expect(engine.onSighting(t0.add(const Duration(seconds: 5)), false),
        SyncDecision.skip);
    expect(engine.onSighting(t0.add(const Duration(seconds: 55)), false),
        SyncDecision.skip);
    expect(engine.onSighting(t0.add(const Duration(seconds: 65)), false),
        SyncDecision.sync);
  });

  test('a synced unit is left alone until the daily refresh', () {
    final engine = AutoDimEngine();
    expect(engine.onSighting(t0, false), SyncDecision.sync);
    engine.recordSuccess(t0);
    // Now it advertises synced: nothing to do for a long time.
    expect(engine.onSighting(t0.add(const Duration(minutes: 5)), true),
        SyncDecision.skip);
    expect(engine.onSighting(t0.add(const Duration(hours: 12)), true),
        SyncDecision.skip);
    // A full day on: freshen the drifting sun times.
    expect(engine.onSighting(t0.add(const Duration(hours: 25)), true),
        SyncDecision.sync);
  });

  test('no manufacturer data: reappearance after a gap reads as a reboot',
      () {
    final engine = AutoDimEngine();
    // First sighting ever: sync (we know nothing better).
    expect(engine.onSighting(t0, null), SyncDecision.sync);
    engine.recordSuccess(t0);
    // Steady visibility: the unit kept power, and with it the clock.
    var t = t0;
    for (var i = 0; i < 5; i++) {
      t = t.add(const Duration(seconds: 30));
      expect(engine.onSighting(t, null), SyncDecision.skip);
    }
    // Gone for four minutes (car restarted), back again: sync.
    t = t.add(const Duration(minutes: 4));
    expect(engine.onSighting(t, null), SyncDecision.sync);
  });

  test('short dropouts under the reboot gap are not reboots', () {
    final engine = AutoDimEngine();
    expect(engine.onSighting(t0, null), SyncDecision.sync);
    engine.recordSuccess(t0);
    // 90 s of silence (walked to the far side of the car park) is below
    // the 3-minute gap: no resync.
    expect(engine.onSighting(t0.add(const Duration(seconds: 90)), null),
        SyncDecision.skip);
  });

  test('reset forgets sightings but keeps the last success', () {
    final engine = AutoDimEngine();
    expect(engine.onSighting(t0, null), SyncDecision.sync);
    engine.recordSuccess(t0);
    engine.reset();
    // Fresh watch: the next sighting reads as new, worth one relay.
    expect(engine.onSighting(t0.add(const Duration(minutes: 2)), null),
        SyncDecision.sync);
    expect(engine.lastSuccess, t0);
  });
}
