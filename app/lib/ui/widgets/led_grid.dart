/// The signature component: a 6x10 LED matrix rendered like the device —
/// dark well, rounded cells, lit cells glowing in their own boosted color.
/// With [onPaint] set it becomes the editor's paint surface (tap and drag
/// stamp cells; the callback owns the tool semantics).
library;

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';

import '../../models/models.dart';
import '../../theme.dart';

class LedGrid extends StatelessWidget {
  final List<String> rows;
  final Rgb color;

  /// null = light '#' only (faces); 1-8 = light digits at or below.
  final int? strength;

  /// Editor mode: show digits as glyphs instead of dark cells.
  final bool editing;
  final double cellSize;
  final void Function(int row, int col)? onPaint; // drag stroke
  final void Function(int row, int col)? onTapCell; // single tap
  final void Function()? onStrokeStart;
  final void Function(int row, int col)? onPickUp; // long-press eyedropper

  const LedGrid({
    super.key,
    required this.rows,
    required this.color,
    this.strength,
    this.editing = false,
    this.cellSize = 16,
    this.onPaint,
    this.onTapCell,
    this.onStrokeStart,
    this.onPickUp,
  });

  static const _gap = 2.0;
  static const _pad = 8.0;

  (int, int)? _cellAt(Offset position) {
    final col = ((position.dx - _pad) / (cellSize + _gap)).floor();
    final row = ((position.dy - _pad) / (cellSize + _gap)).floor();
    if (row < 0 || row >= 6 || col < 0 || col >= 10) return null;
    return (row, col);
  }

  @override
  Widget build(BuildContext context) {
    final width = _pad * 2 + 10 * cellSize + 9 * _gap;
    final height = _pad * 2 + 6 * cellSize + 5 * _gap;
    Widget grid = CustomPaint(
      size: Size(width, height),
      painter: _LedPainter(rows, color, strength, editing, cellSize),
    );
    if (onPaint != null) {
      grid = GestureDetector(
        // The CustomPaint child doesn't hit-test; without opaque the pan
        // never reaches us and painting silently does nothing. down keeps
        // the stroke anchored to the touched cell instead of wherever the
        // recognizer finally beat the surrounding scroll view.
        behavior: HitTestBehavior.opaque,
        dragStartBehavior: DragStartBehavior.down,
        onTapUp: (d) {
          onStrokeStart?.call();
          final cell = _cellAt(d.localPosition);
          if (cell != null) (onTapCell ?? onPaint!)(cell.$1, cell.$2);
        },
        onPanStart: (d) {
          onStrokeStart?.call();
          final cell = _cellAt(d.localPosition);
          if (cell != null) onPaint!(cell.$1, cell.$2);
        },
        onPanUpdate: (d) {
          final cell = _cellAt(d.localPosition);
          if (cell != null) onPaint!(cell.$1, cell.$2);
        },
        onLongPressStart: onPickUp == null
            ? null
            : (d) {
                final cell = _cellAt(d.localPosition);
                if (cell != null) onPickUp!(cell.$1, cell.$2);
              },
        child: grid,
      );
    }
    return grid;
  }
}

class _LedPainter extends CustomPainter {
  final List<String> rows;
  final Rgb color;
  final int? strength;
  final bool editing;
  final double cell;

  _LedPainter(this.rows, this.color, this.strength, this.editing, this.cell);

  @override
  void paint(Canvas canvas, Size size) {
    final wellPaint = Paint()..color = R8wColors.well;
    canvas.drawRRect(
      RRect.fromRectAndRadius(Offset.zero & size, const Radius.circular(12)),
      wellPaint,
    );
    final lit = boost(color.r, color.g, color.b);
    final offPaint = Paint()..color = const Color(0xFF241F2A);
    final litPaint = Paint()..color = lit;
    final glowPaint = Paint()
      ..color = lit.withValues(alpha: 0.55)
      ..maskFilter = MaskFilter.blur(BlurStyle.normal, cell * 0.4);

    for (var r = 0; r < 6; r++) {
      for (var c = 0; c < 10; c++) {
        final rect = Rect.fromLTWH(
          LedGrid._pad + c * (cell + LedGrid._gap),
          LedGrid._pad + r * (cell + LedGrid._gap),
          cell,
          cell,
        );
        final rrect =
            RRect.fromRectAndRadius(rect, Radius.circular(cell * 0.26));
        final ch = rows[r][c];
        var on = ch == '#';
        if (ch.compareTo('1') >= 0 && ch.compareTo('8') <= 0) {
          on = strength != null && strength! >= int.parse(ch);
        }
        if (on) {
          canvas.drawRRect(rrect.inflate(1), glowPaint);
          canvas.drawRRect(rrect, litPaint);
        } else {
          canvas.drawRRect(rrect, offPaint);
          if (editing && ch != '.' && ch != '#') {
            final painter = TextPainter(
              text: TextSpan(
                text: ch,
                style: TextStyle(
                  color: R8wColors.faint,
                  fontSize: cell * 0.55,
                  fontWeight: FontWeight.w800,
                ),
              ),
              textDirection: TextDirection.ltr,
            )..layout();
            painter.paint(
              canvas,
              rect.center - Offset(painter.width / 2, painter.height / 2),
            );
          }
        }
      }
    }
  }

  @override
  bool shouldRepaint(_LedPainter old) =>
      old.rows != rows ||
      old.color != color ||
      old.strength != strength ||
      old.editing != editing;
}
