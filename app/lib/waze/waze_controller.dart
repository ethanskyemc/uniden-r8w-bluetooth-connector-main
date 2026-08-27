/// Pushes nearby Waze police / camera / crash reports to the panel while
/// the interactive session is up. One report owns the HUD for 90 s; the
/// same identity is then silenced until it leaves the feed. Firmware also
/// expires from first display (identical refreshes do not extend it).
///
/// Location is sent to WzSabre as lat/lon + radius (the SABRE handshake
/// Highway Radar uses). Off by default.
library;

import 'dart:async';
import 'dart:io' show Platform;

import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:geolocator/geolocator.dart';
import 'package:permission_handler/permission_handler.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../autodim/clock_payload.dart';
import '../protocol/client.dart';
import 'waze_feed.dart';
import 'waze_models.dart';

typedef LocationReader = Future<GeoFix?> Function();

class WazeController extends ChangeNotifier {
  bool enabled = false;
  String status =
      'Off — the panel will not show Waze police or camera reports.';
  String? hudText;
  WazePick? lastPick;
  DateTime? lastPushAt;
  String? lastError;

  final WazeFeed feed;
  final LocationReader readLocation;
  final Duration pollEvery;
  final Duration holdFor;
  final bool _usesPlatformLocation;

  R8wClient? _client;
  Timer? _timer;
  Timer? _holdTimer;
  bool _tickRunning = false;
  bool _disposed = false;
  String? _pushed;
  String? _armedId;
  DateTime? _armedAt;
  final Set<String> _silenced = {};

  static const _prefsEnabled = 'waze_relay_enabled';

  WazeController({
    WazeFeed? feed,
    LocationReader? readLocation,
    this.pollEvery = const Duration(seconds: 20),
    this.holdFor = kWazeHudHold,
  })  : feed = feed ?? WazeFeed(),
        readLocation = readLocation ?? _platformLocation,
        _usesPlatformLocation = readLocation == null {
    _hydrate();
  }

  Future<void> _hydrate() async {
    try {
      final prefs = await SharedPreferences.getInstance();
      if (prefs.getBool(_prefsEnabled) == true) {
        await setEnabled(true, persist: false);
      }
    } catch (_) {}
  }

  void _notify() {
    if (!_disposed) notifyListeners();
  }

  @override
  void dispose() {
    _disposed = true;
    _timer?.cancel();
    _holdTimer?.cancel();
    super.dispose();
  }

  Future<void> setEnabled(bool on, {bool persist = true}) async {
    if (enabled == on) return;
    enabled = on;
    if (persist) {
      try {
        final prefs = await SharedPreferences.getInstance();
        await prefs.setBool(_prefsEnabled, on);
      } catch (_) {}
    }
    if (on) {
      await _requestLocation();
      status = _client == null
          ? 'On — will send nearby Waze reports once the panel is linked.'
          : 'Looking around for Waze reports…';
      _notify();
      _armTimer();
      await _tick();
    } else {
      _timer?.cancel();
      _timer = null;
      _holdTimer?.cancel();
      _holdTimer = null;
      _armedId = null;
      _armedAt = null;
      _silenced.clear();
      await _clearPanel();
      hudText = null;
      lastPick = null;
      status =
          'Off — the panel will not show Waze police or camera reports.';
      _notify();
    }
  }

  /// The session hands over its client while ready; null when the link
  /// drops so we stop polling (the HUD self-clears after 90 s).
  void bindClient(R8wClient? client) {
    _client = client;
    if (!enabled) return;
    if (client == null) {
      _timer?.cancel();
      _timer = null;
      _holdTimer?.cancel();
      _pushed = null;
      status =
          'On — will send nearby Waze reports once the panel is linked.';
      _notify();
      return;
    }
    status = 'Looking around for Waze reports…';
    _notify();
    _armTimer();
    unawaited(_tick());
  }

  void _armTimer() {
    _timer?.cancel();
    if (!enabled || _client == null) return;
    _timer = Timer.periodic(pollEvery, (_) => _tick());
  }

  Future<void> _tick() async {
    if (!enabled || _client == null || _tickRunning) return;
    _tickRunning = true;
    try {
      final fix = await readLocation();
      if (fix == null) {
        status = 'Need a location fix to look up nearby Waze reports.';
        _notify();
        return;
      }
      LocationCache.latitude = fix.latitude;
      LocationCache.longitude = fix.longitude;
      final alerts = await feed.fetch(fix);
      _forgetGone(alerts);
      final pick = pickWazeAlert(alerts, fix);
      lastPick = pick;
      lastError = null;
      await _applyPick(pick);
      _notify();
    } catch (error) {
      lastError = error.toString();
      status = _friendlyError(error);
      _notify();
    } finally {
      _tickRunning = false;
    }
  }

  void _forgetGone(List<WazeAlert> alerts) {
    final live = {for (final alert in alerts) alert.identity};
    _silenced.removeWhere((id) => !live.contains(id));
  }

  Future<void> _applyPick(WazePick? pick) async {
    if (pick == null) {
      status = 'No police, cameras, or crashes nearby.';
      _holdTimer?.cancel();
      _holdTimer = null;
      _armedId = null;
      _armedAt = null;
      hudText = null;
      await _push('');
      return;
    }
    final id = pick.alert.identity;
    if (_silenced.contains(id)) {
      status = '${pick.hudText} — held ${holdFor.inSeconds} s, waiting '
          'until it drops off.';
      hudText = null;
      await _push('');
      return;
    }
    final now = DateTime.now();
    if (_armedId == id && _armedAt != null) {
      if (now.difference(_armedAt!) >= holdFor) {
        await _expireArmed(pick.hudText);
        return;
      }
      hudText = pick.hudText;
      status = pick.hudText;
      return;
    }
    _armedId = id;
    _armedAt = now;
    hudText = pick.hudText;
    status = pick.hudText;
    _holdTimer?.cancel();
    _holdTimer = Timer(holdFor, () {
      unawaited(_expireArmed(pick.hudText));
    });
    await _push(pick.hudText);
  }

  Future<void> _expireArmed(String label) async {
    if (_armedId == null) return;
    _silenced.add(_armedId!);
    _armedId = null;
    _armedAt = null;
    _holdTimer?.cancel();
    _holdTimer = null;
    hudText = null;
    status = '$label — held ${holdFor.inSeconds} s.';
    await _push('');
    _notify();
  }

  Future<void> _push(String text) async {
    final client = _client;
    if (client == null) return;
    if (text.isEmpty && _pushed == '') return;
    final ok = text.isEmpty
        ? await client.clearWaze()
        : await client.pushWaze(text);
    if (ok) {
      _pushed = text;
      lastPushAt = DateTime.now();
    }
  }

  Future<void> refresh() => _tick();

  String _friendlyError(Object error) {
    final s = error.toString();
    if (s.contains('not installed')) {
      return 'Install WzSabre on this phone, open it once, then try again.';
    }
    if (s.contains("didn't answer") || s.contains('Highway Radar')) {
      return "WzSabre didn't answer. Leave WzSabre open in the background and try again.";
    }
    if (s.contains('403')) {
      return "Waze's live map is blocked; this phone needs WzSabre.";
    }
    return "Couldn't reach Waze — will try again shortly.";
  }

  Future<void> _clearPanel() async {
    final client = _client;
    if (client == null) {
      _pushed = null;
      return;
    }
    try {
      await client.clearWaze();
    } catch (_) {}
    _pushed = null;
  }

  Future<void> _requestLocation() async {
    if (!_usesPlatformLocation) return;
    try {
      if (!kIsWeb && Platform.isAndroid) {
        await Permission.locationWhenInUse.request();
      }
      var loc = await Geolocator.checkPermission();
      if (loc == LocationPermission.denied) {
        loc = await Geolocator.requestPermission();
      }
    } catch (_) {}
  }
}

Future<GeoFix?> _platformLocation() async {
  try {
    Position? fix = await Geolocator.getLastKnownPosition();
    fix ??= await Geolocator.getCurrentPosition(
        locationSettings: const LocationSettings(
            accuracy: LocationAccuracy.medium,
            timeLimit: Duration(seconds: 8)));
    return GeoFix(fix.latitude, fix.longitude);
  } catch (_) {
    if (LocationCache.hasFix) {
      return GeoFix(LocationCache.latitude!, LocationCache.longitude!);
    }
    return null;
  }
}

final wazeProvider = ChangeNotifierProvider<WazeController>(
    (ref) => WazeController());
