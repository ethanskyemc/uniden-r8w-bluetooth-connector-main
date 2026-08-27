/// Landscape mock of the AMOLED HUD (536×240). Mirrors link state, idle
/// radar style, alerts, speed plate, and Waze strip so the phone shows
/// what the panel is doing — not the old 6×10 LED faces.
library;

import 'dart:math' as math;

import 'package:flutter/material.dart';

import '../../models/models.dart';
import '../../theme.dart';

class HudPreview extends StatefulWidget {
  final LinkState link;
  final bool silent;
  final AlertInfo? alert;
  final RadarStyle radarStyle;
  final Rgb radar;
  final Map<Band, Rgb> bandColors;
  final Map<FaceKey, Rgb> faces;
  final int? speedLimit;
  final bool speedMph;
  final String? street;
  final String? wazeText;
  final bool detectorConnected;
  final bool phoneConnected;

  const HudPreview({
    super.key,
    required this.link,
    required this.silent,
    required this.alert,
    required this.radarStyle,
    required this.radar,
    required this.bandColors,
    this.faces = const {},
    this.speedLimit,
    this.speedMph = true,
    this.street,
    this.wazeText,
    this.detectorConnected = false,
    this.phoneConnected = false,
  });

  @override
  State<HudPreview> createState() => _HudPreviewState();
}

class _HudPreviewState extends State<HudPreview>
    with SingleTickerProviderStateMixin {
  late final AnimationController _tick;

  @override
  void initState() {
    super.initState();
    _tick = AnimationController(vsync: this);
    _syncTick();
  }

  @override
  void didUpdateWidget(covariant HudPreview oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.radarStyle != widget.radarStyle) {
      _syncTick();
    }
  }

  /// Sweep ping-pongs with reverse so value actually reaches 1 (outer ring).
  /// Assigning duration alone leaves the old simulation running and the
  /// highlight dies mid-way.
  void _syncTick() {
    if (widget.radarStyle == RadarStyle.arcs) {
      _tick.duration = const Duration(milliseconds: 3200);
      _tick.repeat(reverse: true);
    } else {
      _tick.duration = const Duration(seconds: 4);
      _tick.repeat();
    }
  }

  @override
  void dispose() {
    _tick.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return AspectRatio(
      aspectRatio: 536 / 240,
      child: ClipRRect(
        borderRadius: BorderRadius.circular(14),
        child: ColoredBox(
          color: Colors.black,
          child: AnimatedBuilder(
            animation: _tick,
            builder: (context, _) => CustomPaint(
              painter: _HudPainter(
                phase: _tick.value,
                link: widget.link,
                silent: widget.silent,
                alert: widget.alert,
                radarStyle: widget.radarStyle,
                radar: widget.radar,
                bandColors: widget.bandColors,
                faces: widget.faces,
                speedLimit: widget.speedLimit,
                speedMph: widget.speedMph,
                street: widget.street,
                wazeText: widget.wazeText,
                detectorConnected: widget.detectorConnected,
                phoneConnected: widget.phoneConnected,
              ),
              child: const SizedBox.expand(),
            ),
          ),
        ),
      ),
    );
  }
}

class _HudPainter extends CustomPainter {
  final double phase;
  final LinkState link;
  final bool silent;
  final AlertInfo? alert;
  final RadarStyle radarStyle;
  final Rgb radar;
  final Map<Band, Rgb> bandColors;
  final Map<FaceKey, Rgb> faces;
  final int? speedLimit;
  final bool speedMph;
  final String? street;
  final String? wazeText;
  final bool detectorConnected;
  final bool phoneConnected;

  _HudPainter({
    required this.phase,
    required this.link,
    required this.silent,
    required this.alert,
    required this.radarStyle,
    required this.radar,
    required this.bandColors,
    required this.faces,
    required this.speedLimit,
    required this.speedMph,
    required this.street,
    required this.wazeText,
    required this.detectorConnected,
    required this.phoneConnected,
  });

  Color _linkHue() {
    final key = switch (link) {
      LinkState.scanning => FaceKey.scanning,
      LinkState.connecting => FaceKey.connecting,
      LinkState.connected => FaceKey.connected,
      LinkState.backoff => FaceKey.backoff,
    };
    final rgb = faces[key];
    if (rgb != null) return boost(rgb.r, rgb.g, rgb.b);
    return switch (link) {
      LinkState.scanning => R8wColors.scanning,
      LinkState.connecting => R8wColors.connecting,
      LinkState.connected => R8wColors.connected,
      LinkState.backoff => R8wColors.backoff,
    };
  }

  @override
  void paint(Canvas canvas, Size size) {
    canvas.drawRect(Offset.zero & size, Paint()..color = Colors.black);

    final waze = wazeText != null && wazeText!.isNotEmpty;
    final contentH = waze ? size.height - size.height * 0.15 : size.height;
    final content = Rect.fromLTWH(0, 0, size.width, contentH);

    if (silent && alert == null) {
      _paintSilent(canvas, content);
      if (waze) _paintWaze(canvas, size, contentH);
      return;
    }

    if (alert != null) {
      _paintAlert(canvas, content, alert!);
    } else if (link != LinkState.connected) {
      _paintLink(canvas, content);
    } else {
      _paintIdle(canvas, content);
    }

    if (!silent) _paintIcons(canvas, content);
    if (waze) _paintWaze(canvas, size, contentH);
  }

  void _paintSilent(Canvas canvas, Rect content) {
    canvas.drawCircle(
      Offset(content.left + 10, content.top + 10),
      3,
      Paint()..color = _linkHue(),
    );
    if (link == LinkState.connected &&
        speedLimit != null &&
        speedLimit! > 0) {
      _paintSign(canvas, content);
    }
  }

  void _paintLink(Canvas canvas, Rect content) {
    final color = _linkHue();
    final title = switch (link) {
      LinkState.scanning => 'SCANNING',
      LinkState.connecting => 'CONNECTING',
      LinkState.backoff => 'RETRY',
      LinkState.connected => 'READY',
    };
    final sub = switch (link) {
      LinkState.scanning => 'looking for detector',
      LinkState.connecting => 'linking',
      LinkState.backoff => 'will scan again',
      LinkState.connected => '',
    };
    _centered(canvas, title, content.center.translate(0, -8), color, 22);
    if (sub.isNotEmpty) {
      _centered(canvas, sub, content.center.translate(0, 16),
          R8wColors.muted, 11);
    }
  }

  void _paintIdle(Canvas canvas, Rect content) {
    final showSign = speedLimit != null && speedLimit! > 0;
    final left = Rect.fromLTWH(
      content.left,
      content.top,
      showSign ? content.width * 0.72 : content.width,
      content.height,
    );
    final cx = left.center.dx;
    final cy = left.center.dy;
    final phosphor = Color.fromARGB(255, radar.r, radar.g, radar.b);

    switch (radarStyle) {
      case RadarStyle.ping:
        _paintPing(canvas, Offset(cx, cy), left.height * 0.36, phosphor);
      case RadarStyle.arcs:
        {
          final origin = Offset(cx, left.bottom - 8);
          final rMax = math.min(cx - left.left, origin.dy - left.top) - 8;
          _paintArcs(canvas, origin, rMax < 24 ? 24 : rMax);
        }
      case RadarStyle.flow:
        _paintFlow(canvas, Offset(cx, cy), left.width * 0.7);
    }

    final named = street != null && street!.isNotEmpty;
    if (named) {
      _centered(canvas, street!, Offset(cx, left.bottom - 14), R8wColors.ink, 10);
    }
    if (showSign) _paintSign(canvas, content);
  }

  void _paintPing(Canvas canvas, Offset c, double r, Color phosphor) {
    final ring = Paint()
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.2
      ..color = phosphor.withValues(alpha: 0.45);
    canvas.drawCircle(c, r, ring);
    canvas.drawCircle(c, r * 2 / 3, ring..color = phosphor.withValues(alpha: 0.22));
    canvas.drawCircle(c, r / 3, ring);
    final pingR = 4 + (r - 4) * phase;
    canvas.drawCircle(
      c,
      pingR,
      Paint()
        ..style = PaintingStyle.stroke
        ..strokeWidth = 1.6
        ..color = phosphor.withValues(alpha: 0.85 - 0.55 * phase),
    );
    canvas.drawCircle(c, 2.4, Paint()..color = phosphor);
  }

  void _paintArcs(Canvas canvas, Offset origin, double rMax) {
    const rings = 7;
    // Controller ping-pongs 0 → 1 → 0; peak is that value (outer ring at 1).
    final peak = phase;
    for (var i = 0; i < rings; i++) {
      final r = rMax * (i + 1) / rings;
      final pos = i / (rings - 1);
      final d = (peak - pos).abs();
      final lit = d < 0.38 ? 1 - d / 0.38 : 0.18;
      final hue = i / rings;
      final color = HSVColor.fromAHSV(0.35 + lit * 0.65, hue * 300, 0.9, 1)
          .toColor();
      // Flutter angles increase clockwise (0 = 3 o'clock), so π sweep from
      // the left is the upper semicircle. Negative sweep drew the clipped
      // underside — only the endpoints showed, as dots on the bottom edge.
      canvas.drawArc(
        Rect.fromCircle(center: origin, radius: r),
        math.pi,
        math.pi,
        false,
        Paint()
          ..style = PaintingStyle.stroke
          ..strokeWidth = 4
          ..strokeCap = StrokeCap.round
          ..color = color,
      );
    }
  }

  void _paintFlow(Canvas canvas, Offset c, double width) {
    final bar = Rect.fromCenter(center: c, width: width, height: 8);
    for (var x = 0.0; x < bar.width; x++) {
      final hue = ((phase + x / bar.width) % 1.0) * 360;
      final paint = Paint()..color = HSVColor.fromAHSV(1, hue, 0.9, 1).toColor();
      canvas.drawRect(
          Rect.fromLTWH(bar.left + x, bar.top, 1, bar.height), paint);
      canvas.drawRect(
          Rect.fromLTWH(bar.left + x, bar.bottom + 6, 1, bar.height / 2),
          Paint()..color = HSVColor.fromAHSV(0.28, hue, 0.8, 0.5).toColor());
    }
  }

  void _paintAlert(Canvas canvas, Rect content, AlertInfo alert) {
    final rgb = bandColors[alert.band] ?? const Rgb(255, 176, 77);
    final color = boost(rgb.r, rgb.g, rgb.b);
    final label = alert.band == Band.laser ? 'LASER' : alert.band.wire;
    _text(canvas, label, Offset(content.left + 12, content.top + 18), color,
        alert.band == Band.laser ? 22 : 28, FontWeight.w800);
    final dir = switch (alert.direction) {
      'F' => 'FRONT',
      'R' => 'REAR',
      'S' => 'SIDE',
      _ => '--',
    };
    _text(canvas, dir, Offset(content.left + 12, content.center.dy + 8),
        color, 11, FontWeight.w700);

    final bars = Rect.fromLTWH(
      content.left + content.width * 0.38,
      content.bottom - 52,
      content.width * 0.36,
      32,
    );
    for (var i = 0; i < 8; i++) {
      final h = 8.0 + i * 3.0;
      final x = bars.left + i * (bars.width / 8);
      final lit = alert.strength > i;
      canvas.drawRRect(
        RRect.fromRectAndRadius(
          Rect.fromLTWH(x, bars.bottom - h, bars.width / 8 - 3, h),
          const Radius.circular(2),
        ),
        Paint()..color = lit ? color : R8wColors.surface2,
      );
    }
    if (speedLimit != null && speedLimit! > 0) _paintSign(canvas, content);
  }

  void _paintSign(Canvas canvas, Rect content) {
    final w = content.width * 0.2;
    final h = content.height * 0.72;
    final rect = RRect.fromRectAndRadius(
      Rect.fromLTWH(content.right - w - 10, content.top + 10, w, h),
      const Radius.circular(6),
    );
    canvas.drawRRect(rect, Paint()..color = Colors.white);
    canvas.drawRRect(
      RRect.fromRectAndRadius(rect.outerRect.deflate(3), const Radius.circular(4)),
      Paint()..color = Colors.black,
    );
    _centered(canvas, '${speedLimit!}', rect.outerRect.center,
        Colors.white, 22);
    _centered(
      canvas,
      speedMph ? 'MPH' : 'KM/H',
      Offset(rect.outerRect.center.dx, rect.outerRect.bottom - 14),
      R8wColors.muted,
      8,
    );
  }

  void _paintIcons(Canvas canvas, Rect content) {
    var x = content.left + 10;
    const y = 8.0;
    if (detectorConnected) {
      _iconPad(canvas, Offset(x, y));
      _bluetooth(canvas, Offset(x + 4, y + 3), R8wColors.scanning);
      x += 26;
    }
    if (phoneConnected) {
      _iconPad(canvas, Offset(x, y));
      _phone(canvas, Offset(x + 5, y + 3), const Color(0xFFE8DCFF));
    }
  }

  void _iconPad(Canvas canvas, Offset o) {
    canvas.drawRRect(
      RRect.fromRectAndRadius(
          Rect.fromLTWH(o.dx, o.dy, 22, 22), const Radius.circular(4)),
      Paint()..color = const Color(0xFF141018),
    );
  }

  void _bluetooth(Canvas canvas, Offset o, Color color) {
    final p = Path()
      ..moveTo(o.dx + 6, o.dy)
      ..lineTo(o.dx + 12, o.dy + 5)
      ..lineTo(o.dx + 6, o.dy + 10)
      ..lineTo(o.dx + 12, o.dy + 15)
      ..lineTo(o.dx + 6, o.dy + 20);
    canvas.drawPath(
      p,
      Paint()
        ..color = color
        ..style = PaintingStyle.stroke
        ..strokeWidth = 1.4
        ..strokeJoin = StrokeJoin.round,
    );
    canvas.drawLine(Offset(o.dx + 6, o.dy), Offset(o.dx + 6, o.dy + 20),
        Paint()
          ..color = color
          ..strokeWidth = 1.4);
    canvas.drawLine(Offset(o.dx + 6, o.dy + 10), Offset(o.dx + 1, o.dy + 5),
        Paint()
          ..color = color
          ..strokeWidth = 1.4);
    canvas.drawLine(Offset(o.dx + 6, o.dy + 10), Offset(o.dx + 1, o.dy + 15),
        Paint()
          ..color = color
          ..strokeWidth = 1.4);
  }

  void _phone(Canvas canvas, Offset o, Color color) {
    canvas.drawRRect(
      RRect.fromRectAndRadius(
          Rect.fromLTWH(o.dx, o.dy, 11, 18), const Radius.circular(2.5)),
      Paint()
        ..color = color
        ..style = PaintingStyle.stroke
        ..strokeWidth = 1.3,
    );
  }

  void _paintWaze(Canvas canvas, Size size, double contentH) {
    final strip = Rect.fromLTWH(0, contentH, size.width, size.height - contentH);
    canvas.drawRect(strip, Paint()..color = const Color(0xFF1A1408));
    canvas.drawRect(
        Rect.fromLTWH(0, contentH, 6, strip.height), Paint()..color = R8wColors.accent);
    _text(canvas, 'WAZE  ${wazeText!}', Offset(14, contentH + 6), R8wColors.ink,
        10, FontWeight.w700);
  }

  void _centered(Canvas canvas, String text, Offset c, Color color, double size) {
    final tp = TextPainter(
      text: TextSpan(
        text: text,
        style: TextStyle(
            color: color, fontSize: size, fontWeight: FontWeight.w800),
      ),
      textDirection: TextDirection.ltr,
    )..layout();
    tp.paint(canvas, Offset(c.dx - tp.width / 2, c.dy - tp.height / 2));
  }

  void _text(Canvas canvas, String text, Offset o, Color color, double size,
      FontWeight weight) {
    final tp = TextPainter(
      text: TextSpan(
        text: text,
        style: TextStyle(color: color, fontSize: size, fontWeight: weight),
      ),
      textDirection: TextDirection.ltr,
    )..layout();
    tp.paint(canvas, o);
  }

  @override
  bool shouldRepaint(covariant _HudPainter old) =>
      old.phase != phase ||
      old.link != link ||
      old.silent != silent ||
      old.alert != alert ||
      old.radarStyle != radarStyle ||
      old.radar != radar ||
      old.faces != faces ||
      old.speedLimit != speedLimit ||
      old.street != street ||
      old.wazeText != wazeText ||
      old.detectorConnected != detectorConnected ||
      old.phoneConnected != phoneConnected;
}
