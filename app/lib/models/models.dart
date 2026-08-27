/// Typed models for the r8w: protocol. Field names and value grammars
/// mirror the firmware exactly (arduino/r8w_status_monitor/panel_protocol.cpp
/// and config_store.cpp); the transcript conformance test keeps them honest.
library;

class Rgb {
  final int r, g, b;
  const Rgb(this.r, this.g, this.b);

  factory Rgb.fromList(List<dynamic> v) =>
      Rgb((v[0] as num).toInt(), (v[1] as num).toInt(), (v[2] as num).toInt());

  factory Rgb.fromHex(String hex) => Rgb(
        int.parse(hex.substring(0, 2), radix: 16),
        int.parse(hex.substring(2, 4), radix: 16),
        int.parse(hex.substring(4, 6), radix: 16),
      );

  String get hex => [r, g, b]
      .map((c) => c.toRadixString(16).padLeft(2, '0').toUpperCase())
      .join();

  @override
  bool operator ==(Object other) =>
      other is Rgb && other.r == r && other.g == g && other.b == b;
  @override
  int get hashCode => Object.hash(r, g, b);
  @override
  String toString() => '#$hex';
}

/// The 14 screens, in the firmware's table order (panel? order).
enum ScreenId {
  greeting('greeting', 'Boot greeting', ScreenGroup.idle, false),
  faceScanning('face_scanning', 'Scanning', ScreenGroup.idle, false),
  faceConnecting('face_connecting', 'Connecting', ScreenGroup.idle, false),
  faceConnected('face_connected', 'Connected', ScreenGroup.idle, false),
  faceBackoff('face_backoff', 'Backoff / fault', ScreenGroup.idle, false),
  alertK('alert_k', 'K band', ScreenGroup.alerts, true),
  alertKa('alert_ka', 'Ka band', ScreenGroup.alerts, true),
  alertX('alert_x', 'X band', ScreenGroup.alerts, true),
  alertOther('alert_other', 'Other (MRCD…)', ScreenGroup.alerts, true),
  alertLaser('alert_laser', 'Laser', ScreenGroup.alerts, true),
  directionFront('direction_front', 'Front', ScreenGroup.direction, true),
  directionRear('direction_rear', 'Rear', ScreenGroup.direction, true),
  directionSide('direction_side', 'Side', ScreenGroup.direction, true),
  facePairing('face_pairing', 'Pairing window', ScreenGroup.idle, false);

  final String wire;
  final String label;
  final ScreenGroup group;

  /// Whether 1-8 strength cells actually light on this screen (alert and
  /// direction screens; digits on faces compile but stay dark).
  final bool hasStrength;

  const ScreenId(this.wire, this.label, this.group, this.hasStrength);

  static ScreenId? fromWire(String wire) {
    for (final id in values) {
      if (id.wire == wire) return id;
    }
    return null;
  }
}

enum ScreenGroup {
  idle('Idle & link'),
  alerts('Alerts'),
  direction('Direction');

  final String label;
  const ScreenGroup(this.label);
}

/// A 6x10 frame in the firmware's screen grammar: '.' off, '#' lit in the
/// screen color, '1'-'8' strength-threshold cells.
class ScreenArt {
  final List<String> rows; // exactly 6 strings of exactly 10 chars
  final Rgb color;
  final bool overridden;

  const ScreenArt(this.rows, this.color, {this.overridden = false});

  factory ScreenArt.fromJson(Map<String, dynamic> json) => ScreenArt(
        (json['rows'] as List).cast<String>(),
        Rgb.fromList(json['color'] as List),
        overridden: json['overridden'] == true,
      );

  /// The exact rule the firmware's screen_valid enforces; the error text
  /// names the first offending cell.
  static String? validate(List<String> rows) {
    if (rows.length != 6) return 'need exactly 6 rows, got ${rows.length}';
    for (var r = 0; r < 6; r++) {
      if (rows[r].length != 10) {
        return 'row ${r + 1} has ${rows[r].length} columns, need 10';
      }
      for (var c = 0; c < 10; c++) {
        final ch = rows[r][c];
        final ok = ch == '.' ||
            ch == '#' ||
            (ch.codeUnitAt(0) >= 0x31 && ch.codeUnitAt(0) <= 0x38);
        if (!ok) return "row ${r + 1} col ${c + 1}: '$ch' is not . # or 1-8";
      }
    }
    return null;
  }

  /// Wire form for screen-set / screen-preview: rows joined by '/'.
  String get wireRows => rows.join('/');

  ScreenArt withCell(int row, int col, String ch) {
    final next = List<String>.from(rows);
    next[row] = next[row].replaceRange(col, col + 1, ch);
    return ScreenArt(next, color, overridden: overridden);
  }

  ScreenArt withColor(Rgb next) => ScreenArt(rows, next, overridden: overridden);
}

enum Band {
  x('x', 'X', 1),
  k('k', 'K', 2),
  ka('ka', 'KA', 3),
  laser('laser', 'LASER', 4),
  other('other', 'OTHER', 0);

  final String key; // config JSON / set= key suffix
  final String wire; // event band string

  /// Severity, mirroring the firmware's band_rank(): laser > Ka > K > X >
  /// other. Declaration order is NOT severity order — never rank by index.
  final int rank;
  const Band(this.key, this.wire, this.rank);

  static Band fromWire(String wire) => values.firstWhere(
        (b) => b.wire == wire.toUpperCase(),
        orElse: () => Band.other,
      );
}

enum FaceKey {
  scanning('scanning'),
  connecting('connecting'),
  connectedNew('connected_new'),
  connected('connected'),
  backoff('backoff');

  final String key;
  const FaceKey(this.key);
}

/// Idle radar animation on the AMOLED HUD (`radar_style`).
enum RadarStyle {
  ping('ping', 'Ping', 'Classic expanding ring'),
  arcs('arcs', 'Sweep', 'Rainbow arcs pulsing outward'),
  flow('flow', 'Flow', 'A spectrum bar that travels');

  final String wire;
  final String label;
  final String subtitle;
  const RadarStyle(this.wire, this.label, this.subtitle);

  static RadarStyle fromWire(String? wire) => values.firstWhere(
        (s) => s.wire == wire,
        orElse: () => RadarStyle.ping,
      );
}

/// The config? document. Mutations go out as one `set=<key>=<value>` line
/// per changed field (the firmware applies one key per line).
class PanelConfig {
  final String mode; // normal | silent
  final int faceLevel;

  /// Whole-panel brightness percent between sunset and sunrise (1-100).
  /// Day is always 100; night only engages once the phone has relayed the
  /// clock (the clock= command / auto-dim relay).
  final int nightPct;
  final int bobMs;
  final int greenMs;
  final int kConfirmMs;
  final bool quietConnect;
  final bool blipKa;
  final bool blipK;
  final int blipMs;
  final Map<Band, bool> bands; // laser is absent: always on
  final Map<Band, Rgb> colors;
  final Map<FaceKey, Rgb> faces;

  /// Idle PPI phosphor on the AMOLED HUD (`color_radar`).
  final Rgb radar;

  /// Idle animation: ping (classic PPI), arcs (rainbow sweep), or flow.
  final RadarStyle radarStyle;

  const PanelConfig({
    required this.mode,
    required this.faceLevel,
    required this.nightPct,
    required this.bobMs,
    required this.greenMs,
    required this.kConfirmMs,
    required this.quietConnect,
    required this.blipKa,
    required this.blipK,
    required this.blipMs,
    required this.bands,
    required this.colors,
    required this.faces,
    required this.radar,
    this.radarStyle = RadarStyle.ping,
  });

  factory PanelConfig.fromJson(Map<String, dynamic> json) {
    final blip = json['blip'] as Map<String, dynamic>;
    final bands = json['bands'] as Map<String, dynamic>;
    final colors = json['colors'] as Map<String, dynamic>;
    final faces = json['faces'] as Map<String, dynamic>;
    return PanelConfig(
      mode: json['mode'] as String,
      faceLevel: (json['face_level'] as num).toInt(),
      // Tolerant: firmware built before the day/night clock omits it.
      nightPct: (json['night_pct'] as num?)?.toInt() ?? 25,
      bobMs: (json['bob_ms'] as num).toInt(),
      greenMs: (json['green_ms'] as num).toInt(),
      kConfirmMs: (json['k_confirm_ms'] as num).toInt(),
      quietConnect: json['quiet_connect'] == true,
      blipKa: blip['ka'] == true,
      blipK: blip['k'] == true,
      blipMs: (blip['ms'] as num).toInt(),
      bands: {
        for (final b in [Band.x, Band.k, Band.ka, Band.other])
          b: bands[b.key] == true,
      },
      colors: {
        for (final b in Band.values) b: Rgb.fromHex(colors[b.key] as String),
      },
      faces: {
        for (final f in FaceKey.values) f: Rgb.fromHex(faces[f.key] as String),
      },
      radar: json['radar'] is String
          ? Rgb.fromHex(json['radar'] as String)
          : const Rgb(0x28, 0xDC, 0x5A),
      radarStyle: RadarStyle.fromWire(json['radar_style'] as String?),
    );
  }

  PanelConfig copyWith({
    String? mode,
    int? faceLevel,
    int? nightPct,
    int? bobMs,
    int? greenMs,
    int? kConfirmMs,
    bool? quietConnect,
    bool? blipKa,
    bool? blipK,
    int? blipMs,
    Map<Band, bool>? bands,
    Map<Band, Rgb>? colors,
    Map<FaceKey, Rgb>? faces,
    Rgb? radar,
    RadarStyle? radarStyle,
  }) =>
      PanelConfig(
        mode: mode ?? this.mode,
        faceLevel: faceLevel ?? this.faceLevel,
        nightPct: nightPct ?? this.nightPct,
        bobMs: bobMs ?? this.bobMs,
        greenMs: greenMs ?? this.greenMs,
        kConfirmMs: kConfirmMs ?? this.kConfirmMs,
        quietConnect: quietConnect ?? this.quietConnect,
        blipKa: blipKa ?? this.blipKa,
        blipK: blipK ?? this.blipK,
        blipMs: blipMs ?? this.blipMs,
        bands: bands ?? this.bands,
        colors: colors ?? this.colors,
        faces: faces ?? this.faces,
        radar: radar ?? this.radar,
        radarStyle: radarStyle ?? this.radarStyle,
      );

  /// The set= lines (key=value) that turn [from] into this config.
  List<String> diff(PanelConfig from) {
    final out = <String>[];
    void num_(String key, int a, int b) {
      if (a != b) out.add('$key=$a');
    }

    void flag(String key, bool a, bool b) {
      if (a != b) out.add('$key=${a ? "on" : "off"}');
    }

    num_('face_level', faceLevel, from.faceLevel);
    num_('night_pct', nightPct, from.nightPct);
    num_('bob_ms', bobMs, from.bobMs);
    num_('green_ms', greenMs, from.greenMs);
    num_('k_confirm_ms', kConfirmMs, from.kConfirmMs);
    num_('blip_ms', blipMs, from.blipMs);
    flag('quiet_connect', quietConnect, from.quietConnect);
    flag('blip_ka', blipKa, from.blipKa);
    flag('blip_k', blipK, from.blipK);
    for (final b in [Band.x, Band.k, Band.ka, Band.other]) {
      flag('band_${b.key}', bands[b]!, from.bands[b]!);
    }
    for (final b in Band.values) {
      if (colors[b] != from.colors[b]) {
        out.add('color_${b.key}=${colors[b]!.hex}');
      }
    }
    for (final f in FaceKey.values) {
      if (faces[f] != from.faces[f]) {
        out.add('face_${f.key}=${faces[f]!.hex}');
      }
    }
    if (radar != from.radar) {
      out.add('color_radar=${radar.hex}');
    }
    if (radarStyle != from.radarStyle) {
      out.add('radar_style=${radarStyle.wire}');
    }
    return out;
  }
}

enum LinkState { scanning, connecting, connected, backoff }

LinkState linkStateFromWire(String wire) => LinkState.values.firstWhere(
      (s) => s.name == wire,
      orElse: () => LinkState.scanning,
    );

class AlertInfo {
  final Band band;
  final int strength; // 1-8
  final String direction; // 0 | F | R | S
  final bool muted;
  const AlertInfo(this.band, this.strength, this.direction, this.muted);

  factory AlertInfo.fromJson(Map<String, dynamic> json) => AlertInfo(
        Band.fromWire(json['band'] as String),
        (json['rssi'] as num).toInt(),
        json['dir'] as String,
        (json['mute'] as num).toInt() != 1,
      );
}

sealed class R8wEvent {
  const R8wEvent();

  static R8wEvent? fromJson(Map<String, dynamic> json) => switch (json['t']) {
        'link' => LinkEvent(linkStateFromWire(json['link'] as String)),
        'alerts' => AlertsEvent([
            for (final a in json['alerts'] as List)
              AlertInfo.fromJson(a as Map<String, dynamic>),
          ]),
        'clear' => const ClearEvent(),
        _ => null,
      };
}

class LinkEvent extends R8wEvent {
  final LinkState link;
  const LinkEvent(this.link);
}

class AlertsEvent extends R8wEvent {
  final List<AlertInfo> alerts;
  const AlertsEvent(this.alerts);

  /// Alerts the panel actually draws (the firmware reports hidden ones —
  /// muted, or K still inside its hold-off — with mute set).
  List<AlertInfo> get visible =>
      alerts.where((a) => !a.muted).toList(growable: false);

  /// The panel's arbitration rule: highest severity owns the panel, then
  /// stronger, then earlier slot. Muted alerts never display.
  AlertInfo? get displayed {
    AlertInfo? best;
    for (final a in visible) {
      if (best == null ||
          a.band.rank > best.band.rank ||
          (a.band == best.band && a.strength > best.strength)) {
        best = a;
      }
    }
    return best;
  }
}

class ClearEvent extends R8wEvent {
  const ClearEvent();
}

/// The clock-ack document: what the unit computed from a clock= relay.
/// All minutes since local midnight; night is the unit's own verdict.
class ClockAck {
  final int nowMin;
  final int sunriseMin;
  final int sunsetMin;
  final bool night;

  const ClockAck({
    required this.nowMin,
    required this.sunriseMin,
    required this.sunsetMin,
    required this.night,
  });

  factory ClockAck.fromJson(Map<String, dynamic> json) => ClockAck(
        nowMin: (json['now'] as num).toInt(),
        sunriseMin: (json['sunrise'] as num).toInt(),
        sunsetMin: (json['sunset'] as num).toInt(),
        night: json['night'] == true,
      );
}

class DeviceInfo {
  final int proto;
  final String build;
  final LinkState link;
  final bool detectorEnrolled;
  final String detectorAddr;
  final String detectorModel;
  final String detectorFw;
  final String detectorSw;
  final bool ownerEnrolled;
  final bool repairOpen;
  final int repairRemainingS;
  final int heap;
  final int uptimeS;

  const DeviceInfo({
    required this.proto,
    required this.build,
    required this.link,
    required this.detectorEnrolled,
    required this.detectorAddr,
    required this.detectorModel,
    required this.detectorFw,
    required this.detectorSw,
    required this.ownerEnrolled,
    required this.repairOpen,
    required this.repairRemainingS,
    required this.heap,
    required this.uptimeS,
  });

  factory DeviceInfo.fromJson(Map<String, dynamic> json) {
    final detector = json['detector'] as Map<String, dynamic>;
    final owner = json['owner'] as Map<String, dynamic>? ?? const {};
    final repair = json['repair'] as Map<String, dynamic>? ?? const {};
    return DeviceInfo(
      proto: (json['proto'] as num).toInt(),
      build: json['build'] as String,
      link: linkStateFromWire(json['link'] as String),
      detectorEnrolled: detector['enrolled'] == true,
      detectorAddr: detector['addr'] as String? ?? '',
      detectorModel: detector['model'] as String? ?? '?',
      detectorFw: detector['fw'] as String? ?? '',
      detectorSw: detector['sw'] as String? ?? '',
      ownerEnrolled: owner['enrolled'] == true,
      repairOpen: repair['open'] == true,
      repairRemainingS: (repair['remaining_s'] as num?)?.toInt() ?? 0,
      heap: (json['heap'] as num?)?.toInt() ?? 0,
      uptimeS: (json['uptime_s'] as num?)?.toInt() ?? 0,
    );
  }
}

/// The panel? document: current mode/link plus every screen's effective art.
class PanelState {
  final String mode;
  final String link;
  final Map<ScreenId, ScreenArt> screens;

  const PanelState(this.mode, this.link, this.screens);

  factory PanelState.fromJson(Map<String, dynamic> json) {
    final screens = <ScreenId, ScreenArt>{};
    for (final s in json['screens'] as List) {
      final m = s as Map<String, dynamic>;
      final id = ScreenId.fromWire(m['id'] as String);
      if (id != null) screens[id] = ScreenArt.fromJson(m);
    }
    return PanelState(
        json['mode'] as String, json['link'] as String, screens);
  }
}
