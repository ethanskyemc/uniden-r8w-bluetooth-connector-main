/// Relays the posted speed limit of the current road to the HUD plate.
///
/// The board has no GNSS. While the panel is linked this polls the phone
/// GPS, asks OpenStreetMap for `maxspeed` on the nearest highway, and
/// pushes `r8w:road=65:mph`. Default on. WzSabre cannot fill this plate:
/// its optional `speed_limit` is a camera-enforcement figure, not the
/// road you are on.
library;

import 'dart:async';
import 'dart:io' show Directory, Platform;

import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:geolocator/geolocator.dart';
import 'package:path_provider/path_provider.dart';
import 'package:permission_handler/permission_handler.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../autodim/clock_payload.dart';
import '../protocol/client.dart';
import '../waze/waze_models.dart';
import 'osm_offline.dart';
import 'osm_speed.dart';

typedef RoadLocationReader = Future<GeoFix?> Function();

class RoadController extends ChangeNotifier {
  bool enabled = true;
  String status = 'On — will fill the speed-limit plate once the panel is linked.';
  PostedLimit? lastLimit;
  String? lastError;

  final OsmSpeedLookup lookup;
  final RoadLocationReader readLocation;
  final Duration pollEvery;
  final bool _usesPlatformLocation;
  final bool _ownsStore;

  OsmOfflineStore? store;
  bool downloading = false;
  double downloadFraction = 0;
  String downloadLabel = '';
  bool _downloadCancel = false;

  R8wClient? _client;
  Timer? _timer;
  bool _tickRunning = false;
  Completer<void>? _tickDone;
  bool _disposed = false;
  int? _pushedLimit;
  bool? _pushedMph;
  String? _pushedStreet;
  GeoFix? _lastFix;
  bool _lastOffline = false;

  static const _prefsEnabled = 'road_relay_enabled';
  static const _moveMeters = 40.0;

  RoadController({
    OsmSpeedLookup? lookup,
    OsmOfflineStore? store,
    RoadLocationReader? readLocation,
    this.pollEvery = const Duration(seconds: 25),
  })  : lookup = lookup ?? OsmSpeedLookup(),
        store = store,
        readLocation = readLocation ?? _platformLocation,
        _usesPlatformLocation = readLocation == null,
        _ownsStore = store == null && lookup == null {
    _ready = _hydrate();
  }

  late final Future<void> _ready;

  Future<void> _hydrate() async {
    try {
      final prefs = await SharedPreferences.getInstance();
      final stored = prefs.getBool(_prefsEnabled);
      if (stored == false) {
        await setEnabled(false, persist: false);
      }
    } catch (_) {}
    if (_ownsStore && !kIsWeb) {
      try {
        final support = await getApplicationSupportDirectory();
        store = OsmOfflineStore(Directory('${support.path}/osm_tiles'));
      } catch (_) {}
    }
    try {
      await store?.loadIndex();
    } catch (_) {}
    _notify();
  }

  void _notify() {
    if (!_disposed) notifyListeners();
  }

  @override
  void dispose() {
    _disposed = true;
    _downloadCancel = true;
    _timer?.cancel();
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
          ? 'On — will fill the speed-limit plate once the panel is linked.'
          : 'Looking up the posted limit…';
      _notify();
      _armTimer();
      await _tick();
    } else {
      _timer?.cancel();
      _timer = null;
      lastLimit = null;
      await _clearPanel();
      status = 'Off — the HUD plate stays on --.';
      _notify();
    }
  }

  void bindClient(R8wClient? client) {
    _client = client;
    if (!enabled) return;
    if (client == null) {
      _timer?.cancel();
      _timer = null;
      _pushedLimit = null;
      _pushedMph = null;
      _pushedStreet = null;
      status =
          'On — will fill the speed-limit plate once the panel is linked.';
      _notify();
      return;
    }
    status = 'Looking up the posted limit…';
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
    if (_tickRunning) {
      await _tickDone?.future;
      return;
    }
    _tickRunning = true;
    final done = Completer<void>();
    _tickDone = done;
    try {
      await _ready;
      if (!enabled || _client == null) return;
      await _requestLocation();
      final fix = await readLocation();
      if (fix == null) {
        status = 'Need a location fix to look up the posted speed limit.';
        _notify();
        return;
      }
      LocationCache.latitude = fix.latitude;
      LocationCache.longitude = fix.longitude;
      final previous = _lastFix;
      _lastFix = fix;
      if (previous != null &&
          lastLimit != null &&
          metersBetween(previous, fix) < _moveMeters) {
        await _push(lastLimit!);
        status = _limitStatus(lastLimit!, offline: _lastOffline);
        _notify();
        return;
      }
      var usedOffline = false;
      PostedLimit? found = await store?.lookup(fix);
      if (found != null) {
        usedOffline = true;
      } else {
        found = await lookup.lookup(fix);
      }
      lastError = null;
      if (found == null) {
        lastLimit = null;
        _lastOffline = false;
        status = 'No posted limit on this stretch.';
        await _clearPanel();
      } else {
        lastLimit = found;
        _lastOffline = usedOffline;
        status = _limitStatus(found, offline: usedOffline);
        await _push(found);
      }
      _notify();
    } catch (error) {
      lastError = error.toString();
      final covered = _lastFix != null &&
          store != null &&
          await store!.hasTile(_lastFix!);
      status = covered
          ? "Couldn't refresh OSM; using the offline map."
          : "Couldn't reach OpenStreetMap. Download an offline map "
              'to keep the plate working without cell data.';
      _notify();
    } finally {
      _tickRunning = false;
      if (!done.isCompleted) done.complete();
      if (_tickDone == done) _tickDone = null;
    }
  }

  String _limitStatus(PostedLimit found, {required bool offline}) {
    final where = found.source.isEmpty
        ? found.label
        : '${found.label} · ${found.source}';
    return offline ? '$where · offline' : where;
  }

  Future<void> _push(PostedLimit limit) async {
    final client = _client;
    if (client == null) return;
    final street = sanitizeRoadStreet(limit.source);
    if (_pushedLimit == limit.limit &&
        _pushedMph == limit.mph &&
        _pushedStreet == street) {
      return;
    }
    final ok = await client.pushRoad(
        limit: limit.limit, mph: limit.mph, street: street);
    if (ok) {
      _pushedLimit = limit.limit;
      _pushedMph = limit.mph;
      _pushedStreet = street;
    }
  }

  Future<void> refresh() async {
    await _ready;
    final inFlight = _tickDone;
    if (inFlight != null) await inFlight.future;
    await _tick();
  }

  Future<void> downloadLosAngeles() => _download(kLosAngelesRegion);

  Future<void> downloadAroundMe() async {
    await _ready;
    await _requestLocation();
    final fix = await readLocation();
    if (fix == null) {
      lastError = 'Need a location fix to download this area.';
      downloadLabel = lastError!;
      _notify();
      return;
    }
    await _download(regionAround(fix));
  }

  Future<void> _download(OsmRegion region) async {
    await _ready;
    final cache = store;
    if (cache == null) {
      lastError = 'Offline maps are not available on this platform.';
      _notify();
      return;
    }
    if (downloading) return;
    downloading = true;
    _downloadCancel = false;
    downloadFraction = 0;
    downloadLabel = 'Starting ${region.name}…';
    lastError = null;
    _notify();
    try {
      await cache.downloadRegion(
        region,
        onProgress: (p) {
          downloadFraction = p.fraction;
          downloadLabel = p.label;
          _notify();
        },
        isCancelled: () => _downloadCancel || _disposed,
      );
      downloadLabel = cache.statusLine;
      unawaited(_tick());
    } catch (error) {
      if (_downloadCancel || _disposed) {
        downloadLabel = cache.statusLine;
      } else {
        lastError = error.toString();
        downloadLabel = friendlyOverpassError(error);
      }
    } finally {
      downloading = false;
      _notify();
    }
  }

  Future<void> clearOfflineMap() async {
    await _ready;
    _downloadCancel = true;
    await store?.clear();
    await store?.dir.create(recursive: true);
    await store?.loadIndex();
    downloadLabel = '';
    downloadFraction = 0;
    _notify();
  }

  Future<void> _clearPanel() async {
    final client = _client;
    _pushedLimit = null;
    _pushedMph = null;
    _pushedStreet = null;
    if (client == null) return;
    try {
      await client.clearRoad();
    } catch (_) {}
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

final roadProvider =
    ChangeNotifierProvider<RoadController>((ref) => RoadController());
