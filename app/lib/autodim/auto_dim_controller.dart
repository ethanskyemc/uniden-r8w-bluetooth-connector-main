/// The auto-dim relay: watches for the panel's advertisement whenever the
/// toggle is on, and when a unit that needs the time shows up (fresh
/// power-on), connects just long enough to hand it the clock and today's
/// sunrise/sunset, then gets out of the way. The unit does the actual
/// dimming at the sun times by itself — no live link is needed at sunset.
///
/// Everything the relay does is narrated: `status`/`log` feed the in-app
/// card, and on Android the same words go to the foreground-service
/// notification, so the user can always see what is happening.
///
/// Platform touches (FlutterBluePlus, geolocator, the foreground service)
/// happen only after the user flips the toggle — constructing this class
/// is inert, which keeps the simulator and the widget tests platform-free.
library;

import 'dart:async';
import 'dart:io' show Platform;

import 'package:flutter/foundation.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';
import 'package:flutter_foreground_task/flutter_foreground_task.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:geolocator/geolocator.dart';
import 'package:permission_handler/permission_handler.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../ble/ble_transport.dart';
import '../models/models.dart';
import '../protocol/client.dart';
import 'auto_dim_engine.dart';
import 'clock_payload.dart';

enum AutoDimPhase { off, watching, syncing, paused }

class AutoDimController extends ChangeNotifier {
  bool enabled = false;
  AutoDimPhase phase = AutoDimPhase.off;

  /// One human sentence about right now (the card's headline).
  String status = 'Off — the panel keeps full brightness day and night.';

  /// The last few relay events, newest first, timestamped.
  final List<String> log = [];

  DateTime? lastSyncAt;
  ClockAck? lastAck;
  ClockPayload? lastPayload;

  final engine = AutoDimEngine();
  bool _sessionActive = false;
  bool _disposed = false;
  StreamSubscription? _scanResults;
  StreamSubscription? _adapterState;
  bool _relaying = false;

  static const _prefsEnabled = 'auto_dim_enabled';
  static const _prefsLat = 'auto_dim_lat';
  static const _prefsLon = 'auto_dim_lon';

  /// The firmware's manufacturer data: company 0xFFFF, 'R', '8', flags.
  static const mfgCompanyId = 0xFFFF;
  static const mfgFlagClockSynced = 0x01;

  AutoDimController() {
    _hydrate();
  }

  Future<void> _hydrate() async {
    try {
      final prefs = await SharedPreferences.getInstance();
      LocationCache.latitude ??= prefs.getDouble(_prefsLat);
      LocationCache.longitude ??= prefs.getDouble(_prefsLon);
      if (prefs.getBool(_prefsEnabled) == true) {
        await setEnabled(true, persist: false);
      }
    } catch (_) {
      // No preferences on this platform (tests): stay off until toggled.
    }
  }

  void _notify() {
    if (!_disposed) notifyListeners();
  }

  @override
  void dispose() {
    _disposed = true;
    _stopWatching();
    super.dispose();
  }

  void _say(String headline, {bool logged = true}) {
    status = headline;
    if (logged) {
      final now = DateTime.now();
      final stamp = '${now.hour.toString().padLeft(2, '0')}:'
          '${now.minute.toString().padLeft(2, '0')}';
      log.insert(0, '$stamp  $headline');
      if (log.length > 30) log.removeRange(30, log.length);
    }
    _updateNotification();
    _notify();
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
      await _requestPermissions();
      await _refreshLocation();
      await _startForegroundService();
      engine.reset();
      _startWatching();
      _say(_watchingWords());
    } else {
      _stopWatching();
      await _stopForegroundService();
      phase = AutoDimPhase.off;
      _say('Off — the panel keeps full brightness day and night.');
    }
  }

  /// The interactive session owns the radio (and the unit's single phone
  /// slot) while it is connecting or connected; the watcher stands down
  /// and resumes when the session lets go. The session hands the clock
  /// over during its own handshake, so nothing is missed meanwhile.
  void setSessionActive(bool active) {
    if (_sessionActive == active) return;
    _sessionActive = active;
    if (!enabled) return;
    if (active) {
      _stopScan();
      phase = AutoDimPhase.paused;
      _say('Standing by while the app is connected — the app sends the '
          'time itself.');
    } else {
      engine.reset();
      _startWatching();
      _say(_watchingWords());
    }
  }

  String _watchingWords() {
    final sun = _sunWords();
    return 'Watching for your panel — when it powers on, this phone sends '
        'it the time$sun.';
  }

  String _sunWords() {
    if (!LocationCache.hasFix) {
      return ' (no location fix yet, so sunrise/sunset default to '
          '6:00/18:00)';
    }
    final p = buildClockPayload(DateTime.now(),
        latitude: LocationCache.latitude, longitude: LocationCache.longitude);
    return ' and today\'s sun times (${_hhmm(p.sunriseMin)}–'
        '${_hhmm(p.sunsetMin)})';
  }

  static String _hhmm(int m) =>
      '${(m ~/ 60).toString().padLeft(2, '0')}:'
      '${(m % 60).toString().padLeft(2, '0')}';

  // ------------------------------------------------------------ permissions

  Future<void> _requestPermissions() async {
    try {
      if (Platform.isAndroid) {
        await [
          Permission.bluetoothScan,
          Permission.bluetoothConnect,
          Permission.notification,
        ].request();
      }
      var loc = await Geolocator.checkPermission();
      if (loc == LocationPermission.denied) {
        loc = await Geolocator.requestPermission();
      }
    } catch (_) {
      // Permission plumbing missing (tests / desktop): carry on, the scan
      // or location call will fail gracefully on its own.
    }
  }

  Future<void> _refreshLocation() async {
    try {
      Position? fix = await Geolocator.getLastKnownPosition();
      fix ??= await Geolocator.getCurrentPosition(
          locationSettings: const LocationSettings(
              accuracy: LocationAccuracy.low,
              timeLimit: Duration(seconds: 8)));
      LocationCache.latitude = fix.latitude;
      LocationCache.longitude = fix.longitude;
      try {
        final prefs = await SharedPreferences.getInstance();
        await prefs.setDouble(_prefsLat, fix.latitude);
        await prefs.setDouble(_prefsLon, fix.longitude);
      } catch (_) {}
    } catch (_) {
      // Keep whatever cached fix we had; the fallback sun times cover the
      // rest and the status text says so.
    }
  }

  // ------------------------------------------------------------ the watcher

  void _startWatching() {
    if (!enabled || _sessionActive) return;
    phase = AutoDimPhase.watching;
    _adapterState ??= FlutterBluePlus.adapterState.listen((s) {
      if (s == BluetoothAdapterState.on) {
        _ensureScanning();
      }
    });
    _ensureScanning();
  }

  Future<void> _ensureScanning() async {
    if (!enabled || _sessionActive || _relaying) return;
    try {
      if (FlutterBluePlus.isScanningNow) return;
      _scanResults?.cancel();
      _scanResults = FlutterBluePlus.onScanResults.listen(_onResults);
      await FlutterBluePlus.startScan(
        withServices: [BleIds.service],
        continuousUpdates: true,
        continuousDivisor: 8,
        androidScanMode: AndroidScanMode.lowPower,
      );
    } catch (_) {
      // Adapter off or unsupported; the adapter-state listener retries.
    }
  }

  void _stopScan() {
    _scanResults?.cancel();
    _scanResults = null;
    try {
      // isScanningNow is a Dart-side flag: a watcher that never scanned
      // (tests, simulator) must not touch the platform on teardown.
      if (FlutterBluePlus.isScanningNow) FlutterBluePlus.stopScan();
    } catch (_) {}
  }

  void _stopWatching() {
    _stopScan();
    _adapterState?.cancel();
    _adapterState = null;
  }

  void _onResults(List<ScanResult> results) {
    if (_relaying || !enabled || _sessionActive) return;
    for (final result in results) {
      final flags = _mfgFlags(result);
      final synced =
          flags == null ? null : (flags & mfgFlagClockSynced) != 0;
      if (engine.onSighting(DateTime.now(), synced) == SyncDecision.sync) {
        _relay(result.device);
        break;
      }
    }
  }

  /// The clock bit from the firmware's manufacturer data, or null when the
  /// platform delivered none (iOS strips it in some background states).
  int? _mfgFlags(ScanResult result) {
    final data = result.advertisementData.manufacturerData[mfgCompanyId];
    if (data == null || data.length < 3) return null;
    if (data[0] != 0x52 || data[1] != 0x38) return null; // 'R' '8'
    return data[2];
  }

  Future<void> _relay(BluetoothDevice device) async {
    _relaying = true;
    phase = AutoDimPhase.syncing;
    _say('Panel spotted — sending it the time…');
    _stopScan();
    await _refreshLocation();
    final payload = buildClockPayload(DateTime.now(),
        latitude: LocationCache.latitude, longitude: LocationCache.longitude);
    lastPayload = payload;

    BleTransport? transport;
    R8wClient? client;
    ClockAck? ack;
    try {
      transport = BleTransport(device);
      await transport.connect();
      client = R8wClient(transport);
      ack = await client.syncClock(
          payload.nowMin, payload.sunriseMin, payload.sunsetMin);
    } catch (_) {
      ack = null;
    } finally {
      try {
        await client?.dispose();
        await transport?.disconnect();
      } catch (_) {}
    }

    if (ack != null) {
      lastSyncAt = DateTime.now();
      lastAck = ack;
      engine.recordSuccess(lastSyncAt!);
      final mode = ack.night
          ? 'night mode (${monitorNightWords(ack)})'
          : 'day mode (dims at ${_hhmm(ack.sunsetMin)})';
      _say('Clock sent — panel is in $mode.');
    } else {
      _say("Couldn't reach the panel (it may be busy with its detector) — "
          'will retry when it advertises again.');
    }
    _relaying = false;
    phase = AutoDimPhase.watching;
    await _ensureScanning();
    _updateNotification();
    _notify();
  }

  static String monitorNightWords(ClockAck ack) =>
      ack.sunriseMin == ack.sunsetMin
          ? 'polar night'
          : 'full brightness at ${_hhmm(ack.sunriseMin)}';

  // ------------------------------------------- Android foreground service

  Future<void> _startForegroundService() async {
    if (kIsWeb || !Platform.isAndroid) return;
    try {
      FlutterForegroundTask.init(
        androidNotificationOptions: AndroidNotificationOptions(
          channelId: 'r8w_auto_dim',
          channelName: 'R8W auto-dim relay',
          channelDescription:
              'Keeps watching for the panel so it gets the time on power-on.',
          channelImportance: NotificationChannelImportance.LOW,
          priority: NotificationPriority.LOW,
        ),
        iosNotificationOptions: const IOSNotificationOptions(
            showNotification: false, playSound: false),
        foregroundTaskOptions: ForegroundTaskOptions(
            eventAction: ForegroundTaskEventAction.nothing()),
      );
      // No callback isolate: the service is a keep-alive so this isolate
      // may keep scanning with the app in the background.
      await FlutterForegroundTask.startService(
        serviceTypes: [ForegroundServiceTypes.connectedDevice],
        notificationTitle: 'R8W auto-dim',
        notificationText: status,
      );
    } catch (_) {
      // Without the service the watcher still works while the app is open.
    }
  }

  Future<void> _stopForegroundService() async {
    if (kIsWeb || !Platform.isAndroid) return;
    try {
      await FlutterForegroundTask.stopService();
    } catch (_) {}
  }

  void _updateNotification() {
    if (kIsWeb) return;
    try {
      if (!Platform.isAndroid || !enabled) return;
      FlutterForegroundTask.updateService(
          notificationTitle: 'R8W auto-dim', notificationText: status);
    } catch (_) {}
  }
}

// ChangeNotifierProvider disposes the notifier itself; no onDispose here.
final autoDimProvider = ChangeNotifierProvider<AutoDimController>(
    (ref) => AutoDimController());
