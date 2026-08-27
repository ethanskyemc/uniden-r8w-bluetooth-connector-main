/// The auto-dim relay's brain, free of any platform type so the tests can
/// drive it with a fake clock. One question, asked on every advertisement
/// sighting: is this the moment to connect and hand the unit the time?
library;

enum SyncDecision { sync, skip }

class AutoDimEngine {
  /// An absence at least this long before a reappearance reads as a power
  /// cycle (the unit lost its clock) when the advertisement carries no
  /// manufacturer data to say so — iOS in the background can strip it.
  final Duration rebootGap;

  /// Minimum spacing between relay attempts, so a unit that keeps
  /// refusing (or a sync that keeps failing mid-connect) is retried
  /// gently instead of hammered on every advertisement.
  final Duration attemptBackoff;

  /// Even a unit that says it is synced gets a refresh this often: sun
  /// times drift a couple of minutes per day, and multi-day trips without
  /// a power cycle would otherwise never update.
  final Duration refreshEvery;

  DateTime? _lastSeen;
  DateTime? _lastAttempt;
  DateTime? _lastSuccess;

  AutoDimEngine({
    this.rebootGap = const Duration(minutes: 3),
    this.attemptBackoff = const Duration(minutes: 1),
    this.refreshEvery = const Duration(hours: 24),
  });

  DateTime? get lastSuccess => _lastSuccess;

  /// [advertisedSynced] is the manufacturer-data clock bit: true/false
  /// when the flag was seen, null when the platform delivered none.
  SyncDecision onSighting(DateTime now, bool? advertisedSynced) {
    final gap = _lastSeen == null ? null : now.difference(_lastSeen!);
    _lastSeen = now;

    if (_lastAttempt != null && now.difference(_lastAttempt!) < attemptBackoff) {
      return SyncDecision.skip;
    }

    final bool wants;
    if (advertisedSynced == false) {
      // The unit says outright it has no clock.
      wants = true;
    } else if (advertisedSynced == true) {
      // It has one; only freshen a long-running unit's sun times.
      wants = _lastSuccess == null || now.difference(_lastSuccess!) >= refreshEvery;
    } else {
      // No flag visible: first sighting ever, or a reappearance after a
      // reboot-sized gap, is the cue. Steady visibility means the unit
      // kept power (and its clock) the whole time.
      final reappeared = gap == null || gap >= rebootGap;
      wants = reappeared &&
          (_lastSuccess == null || now.difference(_lastSuccess!) >= attemptBackoff);
    }
    if (!wants) return SyncDecision.skip;
    _lastAttempt = now;
    return SyncDecision.sync;
  }

  void recordSuccess(DateTime now) => _lastSuccess = now;

  /// Forget sighting history (watcher restarted): the next sighting reads
  /// as fresh, which at worst costs one redundant relay.
  void reset() {
    _lastSeen = null;
    _lastAttempt = null;
  }
}
