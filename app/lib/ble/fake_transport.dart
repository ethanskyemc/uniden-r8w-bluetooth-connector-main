/// The simulator device: implements the whole r8w: command surface with the
/// firmware's defaults and (optionally) loops the classic mock-peripheral
/// drive — K appears, auto-mutes, a double Ka with direction, all clear.
/// UI work and the app e2e tests run against this; the golden-transcript
/// test keeps its response shapes honest against the real firmware.
library;

import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import '../models/models.dart';
import '../models/screen_defaults.dart';
import 'transport.dart';

class FakeDeviceState {
  String mode = 'normal';
  int faceLevel = 12;
  int nightPct = 25;
  int bobMs = 1432;
  int greenMs = 5000;
  int kConfirmMs = 500;
  bool quietConnect = true;
  bool blipKa = true;
  bool blipK = true;
  int blipMs = 80;
  final bands = {Band.x: true, Band.k: true, Band.ka: true, Band.other: true};
  final colors = {
    Band.x: const Rgb(0, 0x38, 0),
    Band.k: const Rgb(0x40, 0x24, 0),
    Band.ka: const Rgb(0x48, 0, 0),
    Band.laser: const Rgb(0xFF, 0, 0),
    Band.other: const Rgb(0x28, 0x28, 0x28),
  };
  final faces = {
    FaceKey.scanning: const Rgb(0, 0, 0xFF),
    FaceKey.connecting: const Rgb(0xFF, 0xAA, 0),
    FaceKey.connectedNew: const Rgb(0, 0xFF, 0),
    FaceKey.connected: const Rgb(0xFF, 0xFF, 0xFF),
    FaceKey.backoff: const Rgb(0xFF, 0, 0),
  };
  Rgb radar = const Rgb(0x28, 0xDC, 0x5A);
  RadarStyle radarStyle = RadarStyle.ping;
  final overrides = <ScreenId, ScreenArt>{};
  bool eventsOn = false;
  String link = 'connected';
  bool detectorEnrolled = true;
  // Phone-relayed clock (the clock= command), like the firmware holds it.
  bool clockSynced = false;
  int clockNow = 0;
  int clockSunrise = 0;
  int clockSunset = 0;
  // Phone-relayed Waze strip (not persisted; firmware also 90 s-expires).
  String wazeText = '';
  // Phone-relayed posted limit (0 / null = unknown, HUD shows --).
  int? roadLimit;
  bool roadMph = true;
  String roadStreet = '';
}

class FakeTransport implements Transport {
  final bool scriptedDrive;
  final Duration commandLatency;
  final state = FakeDeviceState();

  final _states = StreamController<TransportState>.broadcast();
  final _inbound = StreamController<Uint8List>.broadcast();
  final _rx = StringBuffer();
  Timer? _driveTimer;
  int _driveStep = 0;

  FakeTransport({
    this.scriptedDrive = false,
    this.commandLatency = const Duration(milliseconds: 20),
  });

  @override
  Stream<TransportState> get states => _states.stream;
  @override
  Stream<Uint8List> get inbound => _inbound.stream;
  @override
  int get maxWriteLength => 182; // iOS-ish MTU 185 - 3

  @override
  Future<void> connect() async {
    _states.add(TransportState.connecting);
    await Future<void>.delayed(const Duration(milliseconds: 60));
    _states.add(TransportState.bonding);
    await Future<void>.delayed(const Duration(milliseconds: 60));
    _states.add(TransportState.connected);
    if (scriptedDrive) {
      _driveTimer = Timer.periodic(
          const Duration(milliseconds: 700), (_) => _driveTick());
    }
  }

  @override
  Future<void> disconnect() async {
    _driveTimer?.cancel();
    _states.add(TransportState.disconnected);
  }

  @override
  Future<void> write(Uint8List bytes) async {
    _rx.write(utf8.decode(bytes));
    var text = _rx.toString();
    int index;
    while ((index = text.indexOf('\n')) >= 0) {
      final line = text.substring(0, index).replaceAll('\r', '');
      text = text.substring(index + 1);
      if (line.startsWith('r8w:')) {
        final command = line.substring(4);
        Future<void>.delayed(commandLatency, () => _handle(command));
      }
    }
    _rx.clear();
    _rx.write(text);
  }

  void _send(String line) {
    if (_inbound.isClosed) return;
    _inbound.add(Uint8List.fromList(utf8.encode('$line\n')));
  }

  void _sendEvent(Map<String, dynamic> body) {
    if (state.eventsOn) _send('r8w:evt=${jsonEncode(body)}');
  }

  void _driveTick() {
    _driveStep = (_driveStep + 1) % 24;
    switch (_driveStep) {
      case 4: // K appears after its hold-off
        _sendEvent({
          't': 'alerts',
          'alerts': [
            {'band': 'K', 'rssi': 3, 'dir': '0', 'mute': 1},
          ],
        });
      case 7:
        _sendEvent({
          't': 'alerts',
          'alerts': [
            {'band': 'K', 'rssi': 5, 'dir': '0', 'mute': 1},
          ],
        });
      case 9: // detector auto-mutes the K
        _sendEvent({'t': 'clear'});
      case 13: // double Ka with direction
        _sendEvent({
          't': 'alerts',
          'alerts': [
            {'band': 'KA', 'rssi': 7, 'dir': 'F', 'mute': 1},
            {'band': 'KA', 'rssi': 4, 'dir': 'F', 'mute': 1},
          ],
        });
      case 18:
        _sendEvent({'t': 'clear'});
    }
  }

  ScreenArt _effectiveArt(ScreenId id) =>
      state.overrides[id] ?? ScreenArt(defaultScreenRows[id]!, _computedColor(id));

  Rgb _computedColor(ScreenId id) => switch (id) {
        ScreenId.greeting => const Rgb(48, 30, 8),
        ScreenId.faceScanning => state.faces[FaceKey.scanning]!,
        ScreenId.faceConnecting => state.faces[FaceKey.connecting]!,
        ScreenId.faceConnected => state.faces[FaceKey.connected]!,
        ScreenId.faceBackoff => state.faces[FaceKey.backoff]!,
        ScreenId.facePairing => const Rgb(230, 60, 240),
        ScreenId.alertK => state.colors[Band.k]!,
        ScreenId.alertKa ||
        ScreenId.directionFront ||
        ScreenId.directionRear ||
        ScreenId.directionSide =>
          state.colors[Band.ka]!,
        ScreenId.alertX => state.colors[Band.x]!,
        ScreenId.alertOther => state.colors[Band.other]!,
        ScreenId.alertLaser => state.colors[Band.laser]!,
      };

  String _configJson() {
    final s = state;
    return jsonEncode({
      'mode': s.mode,
      'face_level': s.faceLevel,
      'night_pct': s.nightPct,
      'bob_ms': s.bobMs,
      'green_ms': s.greenMs,
      'k_confirm_ms': s.kConfirmMs,
      'quiet_connect': s.quietConnect,
      'blip': {'ka': s.blipKa, 'k': s.blipK, 'ms': s.blipMs},
      'bands': {for (final b in s.bands.keys) b.key: s.bands[b]},
      'colors': {for (final b in Band.values) b.key: s.colors[b]!.hex},
      'faces': {for (final f in FaceKey.values) f.key: s.faces[f]!.hex},
      'radar': s.radar.hex,
      'radar_style': s.radarStyle.wire,
    });
  }

  String? _applySet(String key, String value) {
    final s = state;
    int? number(int min, int max) {
      final v = int.tryParse(value);
      return (v == null || v < min || v > max) ? null : v;
    }

    bool? flag() => switch (value) { 'on' => true, 'off' => false, _ => null };
    Rgb? color() {
      if (!RegExp(r'^[0-9a-fA-F]{6}$').hasMatch(value)) return null;
      return Rgb.fromHex(value);
    }

    switch (key) {
      case 'face_level':
        final v = number(1, 255);
        if (v == null) return 'face_level must be 1-255';
        s.faceLevel = v;
      case 'night_pct':
        final v = number(1, 100);
        if (v == null) return 'night_pct must be 1-100';
        s.nightPct = v;
      case 'bob_ms':
        final v = number(0, 60000);
        if (v == null) return 'bob_ms must be 0-60000';
        s.bobMs = v;
      case 'green_ms':
        final v = number(0, 60000);
        if (v == null) return 'green_ms must be 0-60000';
        s.greenMs = v;
      case 'k_confirm_ms':
        final v = number(0, 10000);
        if (v == null) return 'k_confirm_ms must be 0-10000';
        s.kConfirmMs = v;
      case 'blip_ms':
        final v = number(10, 2000);
        if (v == null) return 'blip_ms must be 10-2000';
        s.blipMs = v;
      case 'quiet_connect':
        final v = flag();
        if (v == null) return 'value must be on or off';
        s.quietConnect = v;
      case 'color_radar':
        final v = color();
        if (v == null) return 'color must be RRGGBB hex';
        s.radar = v;
      case 'radar_style':
        final style = RadarStyle.values.where((r) => r.wire == value).firstOrNull;
        if (style == null) return 'radar_style must be ping, arcs, or flow';
        s.radarStyle = style;
      case 'blip_ka':
        final v = flag();
        if (v == null) return 'value must be on or off';
        s.blipKa = v;
      case 'blip_k':
        final v = flag();
        if (v == null) return 'value must be on or off';
        s.blipK = v;
      case 'band_x' || 'band_k' || 'band_ka' || 'band_other':
        final v = flag();
        if (v == null) return 'value must be on or off';
        final band = Band.values.firstWhere((b) => 'band_${b.key}' == key);
        s.bands[band] = v;
      default:
        if (key.startsWith('color_')) {
          final v = color();
          if (v == null) return 'color must be RRGGBB hex';
          final band =
              Band.values.where((b) => 'color_${b.key}' == key).firstOrNull;
          if (band == null) return 'unknown key';
          s.colors[band] = v;
        } else if (key.startsWith('face_')) {
          final v = color();
          if (v == null) return 'color must be RRGGBB hex';
          final face = FaceKey.values
              .where((f) => 'face_${f.key}' == key)
              .firstOrNull;
          if (face == null) return 'unknown key';
          s.faces[face] = v;
        } else {
          return 'unknown key';
        }
    }
    return null;
  }

  void _handle(String command) {
    final s = state;
    if (command == 'ping?') {
      _send('r8w:pong={"proto":2,"name":"r8w-monitor",'
          '"build":"simulator"}');
    } else if (command == 'info?') {
      _send('r8w:info=${jsonEncode({
            'proto': 2,
            'build': 'simulator',
            'link': s.link,
            'detector': {
              'enrolled': s.detectorEnrolled,
              'addr': s.detectorEnrolled ? 'aa:bb:cc:dd:ee:ff' : '',
              'model': s.detectorEnrolled ? 'R8' : '?',
              'fw': s.detectorEnrolled ? '1.0.9' : '',
              'sw': s.detectorEnrolled ? 'R8W_1.09' : '',
            },
            'owner': {'enrolled': true},
            'repair': {'open': false, 'remaining_s': 0},
            'heap': 150000,
            'uptime_s': 120,
          })}');
    } else if (command == 'link?') {
      _send('r8w:link=${jsonEncode({'mode': s.mode, 'link': s.link})}');
    } else if (command == 'config?') {
      _send('r8w:config=${_configJson()}');
    } else if (command == 'panel?') {
      _send('r8w:panel=${jsonEncode({
            'mode': s.mode,
            'link': s.link,
            'silent_pixel': [0, 9],
            'screens': [
              for (final id in ScreenId.values)
                {
                  'id': id.wire,
                  'color': [
                    _effectiveArt(id).color.r,
                    _effectiveArt(id).color.g,
                    _effectiveArt(id).color.b,
                  ],
                  'overridden': s.overrides.containsKey(id),
                  'rows': _effectiveArt(id).rows,
                },
            ],
          })}');
    } else if (command.startsWith('mode=')) {
      final mode = command.substring(5);
      if (mode != 'normal' && mode != 'silent') {
        _send('r8w:err={"error":"mode must be normal or silent"}');
        return;
      }
      s.mode = mode;
      _send('r8w:mode-ack={"ok":true,"mode":"$mode","persisted":true}');
    } else if (command.startsWith('set=')) {
      final body = command.substring(4);
      final eq = body.indexOf('=');
      if (eq <= 0 || eq == body.length - 1) {
        _send('r8w:err={"error":"set needs key=value"}');
        return;
      }
      final key = body.substring(0, eq);
      final value = body.substring(eq + 1);
      final error = _applySet(key, value);
      if (error != null) {
        _send('r8w:err={"error":"$error"}');
      } else {
        _send('r8w:set-ack={"ok":true,"key":"$key","value":"$value",'
            '"persisted":true}');
      }
    } else if (command.startsWith('screen-set=') ||
        command.startsWith('screen-preview=')) {
      final preview = command.startsWith('screen-preview=');
      final args = command.substring(preview ? 15 : 11);
      if (preview && args == 'clear') {
        _send('r8w:screen-ack={"ok":true,"preview":false}');
        return;
      }
      final parts = args.split(':');
      final id = parts.length == 3 ? ScreenId.fromWire(parts[0]) : null;
      if (id == null) {
        _send('r8w:err={"error":"unknown screen"}');
        return;
      }
      final rows = parts[2].split('/');
      if (ScreenArt.validate(rows) != null) {
        _send('r8w:err={"error":"rows must be 6 rows of 10 characters '
            'from . # 1-8"}');
        return;
      }
      final color =
          parts[1] == '-' ? _effectiveArt(id).color : Rgb.fromHex(parts[1]);
      if (preview) {
        _send('r8w:screen-ack={"ok":true,"id":"${id.wire}","preview":true}');
      } else {
        s.overrides[id] = ScreenArt(rows, color, overridden: true);
        _send('r8w:screen-ack={"ok":true,"id":"${id.wire}",'
            '"persisted":true}');
      }
    } else if (command.startsWith('screen-clear=')) {
      final idText = command.substring(13);
      if (idText == 'all') {
        s.overrides.clear();
        _send('r8w:screen-ack={"ok":true,"id":"all","cleared":true,'
            '"persisted":true}');
        return;
      }
      final id = ScreenId.fromWire(idText);
      if (id == null) {
        _send('r8w:err={"error":"unknown screen"}');
        return;
      }
      s.overrides.remove(id);
      _send('r8w:screen-ack={"ok":true,"id":"${id.wire}","cleared":true,'
          '"persisted":true}');
    } else if (command.startsWith('preview=')) {
      _send('r8w:preview-ack={"ok":true}');
    } else if (command.startsWith('events=')) {
      final on = command.substring(7) == 'on';
      s.eventsOn = on;
      _send('r8w:events-ack={"ok":true,"events":$on}');
    } else if (command == 'unpair-detector!') {
      s.detectorEnrolled = false;
      s.link = 'scanning';
      _send('r8w:unpair-ack={"ok":true,"enrollment":"open"}');
      _sendEvent({'t': 'link', 'link': 'scanning'});
      // The scripted re-enrollment: a detector shows up a few seconds later.
      Timer(const Duration(seconds: 4), () {
        s.detectorEnrolled = true;
        s.link = 'connected';
        _sendEvent({'t': 'link', 'link': 'connected'});
      });
    } else if (command == 'waze?') {
      if (s.wazeText.isEmpty) {
        _send('r8w:waze={"text":null}');
      } else {
        _send('r8w:waze=${jsonEncode({'text': s.wazeText})}');
      }
    } else if (command.startsWith('waze=')) {
      final args = command.substring(5);
      if (args.isEmpty || args == 'clear') {
        s.wazeText = '';
        _send('r8w:waze-ack={"ok":true,"text":null}');
        return;
      }
      if (args.length > 47) {
        _send('r8w:err={"error":"waze text too long"}');
        return;
      }
      for (final code in args.codeUnits) {
        if (code < 32 || code > 126) {
          _send('r8w:err={"error":"waze text must be printable ASCII"}');
          return;
        }
        if (code == 0x22 || code == 0x5C) {
          _send('r8w:err={"error":"waze text cannot contain quotes"}');
          return;
        }
      }
      s.wazeText = args;
      _send('r8w:waze-ack=${jsonEncode({'ok': true, 'text': s.wazeText})}');
    } else if (command == 'road?') {
      if (s.roadLimit == null || s.roadLimit == 0) {
        _send('r8w:road={"limit":null,"unit":"${s.roadMph ? "mph" : "kph"}"}');
      } else if (s.roadStreet.isNotEmpty) {
        _send('r8w:road=${jsonEncode({
          'limit': s.roadLimit,
          'unit': s.roadMph ? 'mph' : 'kph',
          'street': s.roadStreet,
        })}');
      } else {
        _send('r8w:road={"limit":${s.roadLimit},"unit":"${s.roadMph ? "mph" : "kph"}"}');
      }
    } else if (command.startsWith('road=')) {
      final args = command.substring(5);
      if (args.isEmpty || args == 'clear') {
        s.roadLimit = null;
        s.roadStreet = '';
        _send('r8w:road-ack={"ok":true,"limit":null}');
        return;
      }
      final parts = args.split(':');
      final limit = parts.isNotEmpty ? int.tryParse(parts[0]) : null;
      final unit = parts.length > 1 ? parts[1].toLowerCase() : '';
      if (limit == null || limit < 0 || limit > 120) {
        _send('r8w:err={"error":"road needs limit:mph|kph, 0-120, or clear"}');
        return;
      }
      if (unit == 'mph') {
        s.roadMph = true;
      } else if (unit == 'kph' || unit == 'kmh') {
        s.roadMph = false;
      } else {
        _send('r8w:err={"error":"road unit must be mph or kph"}');
        return;
      }
      s.roadStreet = parts.length > 2 ? parts.sublist(2).join(':') : '';
      s.roadLimit = limit == 0 ? null : limit;
      if (s.roadLimit == null) {
        s.roadStreet = '';
        _send('r8w:road-ack={"ok":true,"limit":null}');
      } else if (s.roadStreet.isNotEmpty) {
        _send('r8w:road-ack=${jsonEncode({
          'ok': true,
          'limit': limit,
          'unit': s.roadMph ? 'mph' : 'kph',
          'street': s.roadStreet,
        })}');
      } else {
        _send('r8w:road-ack={"ok":true,"limit":$limit,"unit":"${s.roadMph ? "mph" : "kph"}"}');
      }
    } else if (command.startsWith('clock=')) {
      // Mirrors panel_protocol.cpp: three ':'-separated minute values,
      // now 0-1439, sun times 0-1440; day is sunrise <= now < sunset.
      final parts = command.substring(6).split(':');
      final values = parts.map(int.tryParse).toList();
      if (values.length != 3 ||
          values.any((v) => v == null || v < 0) ||
          values[0]! > 1439 ||
          values[1]! > 1440 ||
          values[2]! > 1440) {
        _send('r8w:err={"error":"clock needs now:sunrise:sunset in minutes '
            'since midnight"}');
        return;
      }
      s.clockSynced = true;
      s.clockNow = values[0]!;
      s.clockSunrise = values[1]!;
      s.clockSunset = values[2]!;
      final night = !(s.clockNow >= s.clockSunrise && s.clockNow < s.clockSunset);
      _send('r8w:clock-ack={"ok":true,"now":${s.clockNow},'
          '"sunrise":${s.clockSunrise},"sunset":${s.clockSunset},'
          '"night":$night}');
    } else if (command == 'phone-window!') {
      _send('r8w:phone-window-ack={"ok":true,"open":true,"window_s":300}');
    } else {
      _send('r8w:err={"error":"unknown command"}');
    }
  }

  Future<void> dispose() async {
    _driveTimer?.cancel();
    await _states.close();
    await _inbound.close();
  }
}
