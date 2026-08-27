/// The typed protocol client: one command in flight at a time, a
/// pending-key map with the waiter registered BEFORE the write goes out (a
/// reply can beat the code after an awaited write — the web page's
/// hard-won comment), and retry policies that tolerate the unit answering
/// up to ~30 s late while it is mid-connect to the detector.
library;

import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import '../ble/transport.dart';
import '../models/models.dart';
import '../road/osm_speed.dart';
import 'line_codec.dart';

class RetryPolicy {
  final Duration timeout;
  final int tries;
  const RetryPolicy(this.timeout, this.tries);

  /// Mirrors serial-panel.html: ping x8 @2 s rides out the detector-connect
  /// stall; bigger reads get x4 @4 s; mutating commands are never re-sent,
  /// they just wait long.
  static const ping = RetryPolicy(Duration(seconds: 2), 8);
  static const query = RetryPolicy(Duration(seconds: 4), 4);
  static const mutate = RetryPolicy(Duration(seconds: 35), 1);
}

class R8wClient {
  final Transport transport;

  /// Fires when a request's first retry happens: the "unit busy…" banner.
  void Function()? onBusy;

  final _events = StreamController<R8wEvent>.broadcast();
  final _log = StreamController<String>.broadcast();
  final _pending = <String, Completer<Map<String, dynamic>?>>{};
  Future<void> _commandQueue = Future.value();
  late final LineFramer _framer;
  StreamSubscription<Uint8List>? _subscription;

  R8wClient(this.transport) {
    _framer = LineFramer(_handleLine);
    _subscription = transport.inbound.listen(_framer.add);
  }

  Stream<R8wEvent> get events => _events.stream;
  Stream<String> get deviceLog => _log.stream;

  String? _inflightKey;

  void _handleLine(String raw) {
    final line = R8wLine.parse(raw);
    switch (line) {
      case R8wResponse(key: 'evt', :final json):
        final event = R8wEvent.fromJson(json);
        if (event != null) _events.add(event);
      case R8wResponse(key: 'err', :final json):
        // Commands are serialized, so an err belongs to the one in-flight
        // request: complete its waiter with the error document (no 'ok'
        // key, so callers read it as a refusal) instead of stalling to the
        // ack timeout.
        final key = _inflightKey;
        final waiter = key == null ? null : _pending.remove(key);
        if (waiter != null) {
          waiter.complete(json);
        } else {
          _log.add(raw);
        }
      case R8wResponse(:final key, :final json):
        final waiter = _pending.remove(key);
        if (waiter != null) {
          waiter.complete(json);
        } else {
          _log.add(raw); // unclaimed reply: surface, don't lose
        }
      case R8wLog(:final text):
        _log.add(text);
    }
  }

  /// One command, one keyed reply. Serialized: the firmware processes one
  /// line at a time and the pending map holds one waiter per key.
  Future<Map<String, dynamic>?> request(
    String command,
    String replyKey,
    RetryPolicy policy,
  ) {
    final result = Completer<Map<String, dynamic>?>();
    _commandQueue = _commandQueue.then((_) async {
      for (var attempt = 0; attempt < policy.tries; attempt++) {
        if (attempt == 1) onBusy?.call();
        final waiter = Completer<Map<String, dynamic>?>();
        _pending[replyKey]?.complete(null); // stale waiter, resolve out
        _pending[replyKey] = waiter;
        _inflightKey = replyKey;
        try {
          await transport
              .write(Uint8List.fromList(utf8.encode('$r8wPrefix$command\n')));
        } catch (_) {
          _pending.remove(replyKey);
          _inflightKey = null;
          result.complete(null);
          return;
        }
        final reply = await waiter.future
            .timeout(policy.timeout, onTimeout: () => null);
        if (identical(_pending[replyKey], waiter)) _pending.remove(replyKey);
        _inflightKey = null;
        if (reply != null) {
          result.complete(reply);
          return;
        }
      }
      result.complete(null);
    });
    return result.future;
  }

  // ---- typed commands ------------------------------------------------------

  Future<Map<String, dynamic>?> ping() =>
      request('ping?', 'pong', RetryPolicy.ping);

  Future<DeviceInfo?> info() async {
    final json = await request('info?', 'info', RetryPolicy.query);
    return json == null ? null : DeviceInfo.fromJson(json);
  }

  Future<PanelConfig?> fetchConfig() async {
    final json = await request('config?', 'config', RetryPolicy.query);
    return json == null ? null : PanelConfig.fromJson(json);
  }

  Future<PanelState?> fetchPanel() async {
    final json = await request('panel?', 'panel', RetryPolicy.query);
    return json == null ? null : PanelState.fromJson(json);
  }

  Future<bool> setMode(String mode) async {
    final ack = await request('mode=$mode', 'mode-ack', RetryPolicy.mutate);
    return ack?['ok'] == true;
  }

  /// Applies a list of set= key=value pairs sequentially (the firmware
  /// takes one key per line). Returns the keys that failed.
  Future<List<String>> setValues(List<String> pairs) async {
    final failed = <String>[];
    for (final pair in pairs) {
      final ack = await request('set=$pair', 'set-ack', RetryPolicy.mutate);
      if (ack?['ok'] != true) failed.add(pair.split('=').first);
    }
    return failed;
  }

  Future<bool> writeScreen(ScreenId id, ScreenArt art,
      {bool keepColor = false}) async {
    final color = keepColor ? '-' : art.color.hex;
    final ack = await request(
      'screen-set=${id.wire}:$color:${art.wireRows}',
      'screen-ack',
      RetryPolicy.mutate,
    );
    return ack?['ok'] == true;
  }

  Future<bool> previewScreen(ScreenId id, ScreenArt art) async {
    final ack = await request(
      'screen-preview=${id.wire}:${art.color.hex}:${art.wireRows}',
      'screen-ack',
      RetryPolicy.mutate,
    );
    return ack?['ok'] == true;
  }

  Future<bool> previewClear() async {
    final ack = await request(
        'screen-preview=clear', 'screen-ack', RetryPolicy.mutate);
    return ack?['ok'] == true;
  }

  Future<bool> clearScreen(ScreenId id) async {
    final ack = await request(
        'screen-clear=${id.wire}', 'screen-ack', RetryPolicy.mutate);
    return ack?['ok'] == true;
  }

  Future<bool> previewAlert(Band band, int strength, String direction) async {
    final ack = await request(
      'preview=${band.key}:$strength:$direction',
      'preview-ack',
      RetryPolicy.mutate,
    );
    return ack?['ok'] == true;
  }

  /// Relays wall-clock time and today's sun schedule (all minutes since
  /// local midnight) — the unit has no RTC and uses this for day/night
  /// brightness. Returns the unit's verdict, or null when it refused (an
  /// older firmware answers "unknown command") or never answered.
  Future<ClockAck?> syncClock(int nowMin, int sunriseMin, int sunsetMin) async {
    final ack = await request(
      'clock=$nowMin:$sunriseMin:$sunsetMin',
      'clock-ack',
      RetryPolicy.mutate,
    );
    if (ack?['ok'] != true) return null;
    return ClockAck.fromJson(ack!);
  }

  /// Paints the HUD hazard strip. Empty / `clear` hides it. Firmware
  /// expires a stale strip 90 s after it first appeared; an identical
  /// refresh does not extend that clock.
  Future<bool> pushWaze(String text) async {
    final ack = await request('waze=$text', 'waze-ack', RetryPolicy.mutate);
    return ack?['ok'] == true;
  }

  Future<bool> clearWaze() async {
    final ack = await request('waze=clear', 'waze-ack', RetryPolicy.mutate);
    return ack?['ok'] == true;
  }

  /// Paints the HUD posted-limit plate. `clear` / 0 hides it. Optional
  /// [street] is the OSM name shown under the idle radar.
  Future<bool> pushRoad(
      {required int limit, required bool mph, String street = ''}) async {
    final unit = mph ? 'mph' : 'kph';
    final cleaned = sanitizeRoadStreet(street);
    final body = cleaned.isEmpty
        ? 'road=$limit:$unit'
        : 'road=$limit:$unit:$cleaned';
    final ack = await request(body, 'road-ack', RetryPolicy.mutate);
    return ack?['ok'] == true;
  }

  Future<bool> clearRoad() async {
    final ack = await request('road=clear', 'road-ack', RetryPolicy.mutate);
    return ack?['ok'] == true;
  }

  Future<bool> setEvents(bool on) async {
    final ack = await request(
        'events=${on ? "on" : "off"}', 'events-ack', RetryPolicy.mutate);
    return ack?['ok'] == true;
  }

  Future<bool> unpairDetector() async {
    final ack =
        await request('unpair-detector!', 'unpair-ack', RetryPolicy.mutate);
    return ack?['ok'] == true;
  }

  Future<int?> openPhoneWindow() async {
    final ack = await request(
        'phone-window!', 'phone-window-ack', RetryPolicy.mutate);
    if (ack?['ok'] != true) return null;
    return (ack!['window_s'] as num).toInt();
  }

  Future<void> dispose() async {
    await _subscription?.cancel();
    for (final waiter in _pending.values) {
      waiter.complete(null);
    }
    _pending.clear();
    // Deliberately NOT closed: the controllers are ours and listener-free
    // by now, and closing a broadcast controller inside a fake-async test
    // zone wedges the microtask queue (its done-delivery loop never
    // yields). Dropping them leaks nothing the GC can't take.
  }
}
