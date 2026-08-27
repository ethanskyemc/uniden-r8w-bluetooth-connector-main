/// The flagship pixel editor: device-style preview with a strength slider,
/// a paintable 6x10 grid (tap stamps, drag paints, long-press picks up a
/// cell's tool), Off/Lit/Strength tools, undo/redo, live streaming to the
/// physical panel, save/revert/reset-to-default.
library;

import 'dart:async';

import 'package:flex_color_picker/flex_color_picker.dart';
import 'package:flutter/material.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../models/models.dart';
import '../models/screen_defaults.dart';
import '../state/session.dart';
import '../theme.dart';
import 'widgets/led_grid.dart';

enum _Tool { off, lit, digit }

class EditorPage extends ConsumerStatefulWidget {
  final ScreenId id;
  final ScreenArt initial;
  const EditorPage({super.key, required this.id, required this.initial});

  @override
  ConsumerState<EditorPage> createState() => _EditorPageState();
}

class _EditorPageState extends ConsumerState<EditorPage> {
  late ScreenArt _art = widget.initial;

  /// What the unit currently holds — the target of "Revert". Advances on
  /// every successful save so a second edit reverts to the saved frame.
  late ScreenArt _saved = widget.initial;
  _Tool _tool = _Tool.lit;
  int _digit = 5;
  int _strength = 5;
  bool _live = false;
  bool _dirty = false;
  final _undo = <ScreenArt>[];
  final _redo = <ScreenArt>[];
  Timer? _streamDebounce;

  String get _toolChar => switch (_tool) {
        _Tool.off => '.',
        _Tool.lit => '#',
        _Tool.digit => '$_digit',
      };

  void _pushUndo() {
    _undo.add(_art);
    if (_undo.length > 100) _undo.removeAt(0);
    _redo.clear();
  }

  void _paint(int row, int col, {bool stroke = false}) {
    var ch = _toolChar;
    // Tap-toggle for Lit only: never mid-stroke, so dragging can't flicker.
    if (!stroke && _tool == _Tool.lit && _art.rows[row][col] == '#') {
      ch = '.';
    }
    if (_art.rows[row][col] == ch) return;
    setState(() {
      _art = _art.withCell(row, col, ch);
      _dirty = true;
    });
    _streamIfLive();
  }

  void _pickUp(int row, int col) {
    final ch = _art.rows[row][col];
    setState(() {
      if (ch == '.') {
        _tool = _Tool.off;
      } else if (ch == '#') {
        _tool = _Tool.lit;
      } else {
        _tool = _Tool.digit;
        _digit = int.parse(ch);
      }
    });
    ScaffoldMessenger.of(context).showSnackBar(SnackBar(
      duration: const Duration(seconds: 1),
      content: Text('Picked up: ${switch (ch) {
        '.' => 'Off',
        '#' => 'Lit',
        _ => 'Strength $ch',
      }}'),
    ));
  }

  void _streamIfLive() {
    if (!_live) return;
    _streamDebounce?.cancel();
    _streamDebounce = Timer(const Duration(milliseconds: 300), () {
      // Re-check: the toggle may have gone off during the debounce, and a
      // late frame would re-light a panel the user just released.
      if (!_live) return;
      ref.read(sessionProvider).client?.previewScreen(widget.id, _art);
    });
  }

  Future<void> _save() async {
    final session = ref.read(sessionProvider);
    final messenger = ScaffoldMessenger.of(context);
    final saved = _art;
    final ok = await session.client?.writeScreen(widget.id, saved) ?? false;
    if (ok) {
      await session.refreshPanel();
      if (!mounted) return;
      setState(() {
        // Revert now means "back to what the unit has", which is what we
        // just saved — not the art this page opened with.
        _saved = saved;
        _dirty = _art != saved;
      });
      messenger.showSnackBar(
          const SnackBar(content: Text('Saved. It survives reboots now')));
    } else {
      messenger.showSnackBar(const SnackBar(
          content: Text("The unit didn't confirm; still unsaved")));
    }
  }

  Future<void> _resetToDefault() async {
    final session = ref.read(sessionProvider);
    _pushUndo();
    final ok = await session.client?.clearScreen(widget.id) ?? false;
    if (ok) await session.refreshPanel();
    if (!mounted) return;
    setState(() {
      _art = session.panel?.screens[widget.id] ??
          ScreenArt(defaultScreenRows[widget.id]!, _art.color);
      _saved = _art;
      _dirty = false;
    });
  }

  @override
  void dispose() {
    _streamDebounce?.cancel();
    if (_live) {
      ref.read(sessionProvider).client?.previewClear();
    }
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(
        title: Text(widget.id.label, style: const TextStyle(fontSize: 18)),
        actions: [
          IconButton(
            icon: const Icon(Icons.undo),
            onPressed: _undo.isEmpty
                ? null
                : () => setState(() {
                      _redo.add(_art);
                      _art = _undo.removeLast();
                      _dirty = true;
                      _streamIfLive();
                    }),
          ),
          IconButton(
            icon: const Icon(Icons.redo),
            onPressed: _redo.isEmpty
                ? null
                : () => setState(() {
                      _undo.add(_art);
                      _art = _redo.removeLast();
                      _dirty = true;
                      _streamIfLive();
                    }),
          ),
          PopupMenuButton<String>(
            onSelected: (choice) {
              if (choice == 'reset') _resetToDefault();
            },
            itemBuilder: (_) => const [
              PopupMenuItem(
                  value: 'reset', child: Text('Reset to default art')),
            ],
          ),
        ],
      ),
      body: ListView(
        padding: const EdgeInsets.symmetric(horizontal: 16),
        children: [
          Card(
            child: Padding(
              padding: const EdgeInsets.all(14),
              child: Column(
                children: [
                  Center(
                    child: LedGrid(
                      rows: _art.rows,
                      color: _art.color,
                      strength: widget.id.hasStrength ? _strength : null,
                      cellSize: 15,
                    ),
                  ),
                  if (widget.id.hasStrength)
                    Row(
                      children: [
                        const Text('strength',
                            style: TextStyle(
                                color: R8wColors.muted, fontSize: 13)),
                        Expanded(
                          child: Slider(
                            min: 1,
                            max: 8,
                            divisions: 7,
                            value: _strength.toDouble(),
                            onChanged: (v) =>
                                setState(() => _strength = v.round()),
                          ),
                        ),
                        Text('$_strength',
                            style: const TextStyle(
                                fontWeight: FontWeight.w800)),
                      ],
                    ),
                ],
              ),
            ),
          ),
          Card(
            child: Padding(
              padding: const EdgeInsets.all(12),
              child: Column(
                children: [
                  Center(
                    child: LedGrid(
                      rows: _art.rows,
                      color: _art.color,
                      strength: 9, // editor grid: every painted cell shows
                      editing: true,
                      cellSize: 28,
                      onStrokeStart: _pushUndo,
                      onPaint: (r, c) => _paint(r, c, stroke: true),
                      onTapCell: (r, c) => _paint(r, c),
                      onPickUp: _pickUp,
                    ),
                  ),
                  const SizedBox(height: 12),
                  SegmentedButton<_Tool>(
                    segments: [
                      const ButtonSegment(
                          value: _Tool.off, label: Text('Off')),
                      const ButtonSegment(
                          value: _Tool.lit, label: Text('Lit')),
                      ButtonSegment(
                        value: _Tool.digit,
                        label: Text('Strength $_digit'),
                        enabled: widget.id.hasStrength,
                      ),
                    ],
                    selected: {_tool},
                    onSelectionChanged: (selection) =>
                        setState(() => _tool = selection.first),
                  ),
                  if (widget.id.hasStrength && _tool == _Tool.digit)
                    Padding(
                      padding: const EdgeInsets.only(top: 10),
                      child: Wrap(
                        spacing: 6,
                        children: [
                          for (var d = 1; d <= 8; d++)
                            ChoiceChip(
                              label: Text('$d'),
                              selected: _digit == d,
                              onSelected: (_) =>
                                  setState(() => _digit = d),
                            ),
                        ],
                      ),
                    ),
                  if (!widget.id.hasStrength)
                    const Padding(
                      padding: EdgeInsets.only(top: 8),
                      child: Text(
                        'Strength cells only light on alert and direction '
                        'screens.',
                        style:
                            TextStyle(color: R8wColors.faint, fontSize: 12),
                      ),
                    ),
                  const SizedBox(height: 12),
                  Row(
                    children: [
                      const Text('color  ',
                          style: TextStyle(
                              color: R8wColors.muted, fontSize: 13)),
                      InkWell(
                        onTap: _pickColor,
                        child: Container(
                          width: 34,
                          height: 34,
                          decoration: BoxDecoration(
                            color: boost(
                                _art.color.r, _art.color.g, _art.color.b),
                            borderRadius: BorderRadius.circular(10),
                            border: Border.all(
                                color: R8wColors.line, width: 2),
                          ),
                        ),
                      ),
                      const Spacer(),
                      const Text('Show on panel ',
                          style: TextStyle(
                              color: R8wColors.muted, fontSize: 13)),
                      Switch(
                        value: _live,
                        onChanged: (on) {
                          setState(() => _live = on);
                          if (on) {
                            _streamIfLive();
                          } else {
                            ref
                                .read(sessionProvider)
                                .client
                                ?.previewClear();
                          }
                        },
                      ),
                    ],
                  ),
                ],
              ),
            ),
          ),
          Row(
            children: [
              Expanded(
                child: OutlinedButton(
                  onPressed: !_dirty
                      ? null
                      : () => setState(() {
                            _pushUndo();
                            _art = _saved;
                            _dirty = false;
                          }),
                  child: const Text('Revert'),
                ),
              ),
              const SizedBox(width: 10),
              Expanded(
                child: FilledButton(
                  onPressed: _dirty ? _save : null,
                  child: const Text('Save to panel'),
                ),
              ),
            ],
          ),
          const Padding(
            padding: EdgeInsets.all(10),
            child: Text(
              'tip: drag to paint · long-press a cell to pick up its tool',
              textAlign: TextAlign.center,
              style: TextStyle(color: R8wColors.faint, fontSize: 12),
            ),
          ),
        ],
      ),
    );
  }

  Future<void> _pickColor() async {
    var chosen = Color.fromARGB(255, _art.color.r, _art.color.g, _art.color.b);
    final ok = await showDialog<bool>(
      context: context,
      builder: (context) => AlertDialog(
        backgroundColor: R8wColors.surface,
        content: SingleChildScrollView(
          child: ColorPicker(
            color: chosen,
            onColorChanged: (c) => chosen = c,
            pickersEnabled: const {
              ColorPickerType.wheel: true,
              ColorPickerType.primary: false,
              ColorPickerType.accent: false,
            },
            enableShadesSelection: false,
          ),
        ),
        actions: [
          TextButton(
              onPressed: () => Navigator.pop(context, false),
              child: const Text('Cancel')),
          FilledButton(
              onPressed: () => Navigator.pop(context, true),
              child: const Text('Use color')),
        ],
      ),
    );
    if (ok == true) {
      _pushUndo();
      setState(() {
        _art = _art.withColor(Rgb(
            (chosen.r * 255).round(),
            (chosen.g * 255).round(),
            (chosen.b * 255).round()));
        _dirty = true;
      });
      _streamIfLive();
    }
  }
}
