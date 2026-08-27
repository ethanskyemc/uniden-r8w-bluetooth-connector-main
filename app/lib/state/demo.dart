/// A one-off show-and-tell on the physical panel: walks every screen the
/// unit can pull — faces, alerts, directions, the pairing face — using the
/// volatile screen-preview command, so nothing persists and the panel
/// falls back to live state the moment the tour ends (or a real alert
/// lands, which always outranks a preview). Cancellable mid-run.
library;

import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../models/models.dart';
import 'session.dart';

class PanelDemo extends ChangeNotifier {
  final Session session;
  bool running = false;
  int index = 0;
  int total = 0;
  String? currentLabel;
  bool _cancelled = false;

  PanelDemo(this.session);

  static const stepDuration = Duration(milliseconds: 2200);

  Future<void> run() async {
    final client = session.client;
    final panel = session.panel;
    if (client == null || panel == null || running) return;
    running = true;
    _cancelled = false;
    final entries = [
      for (final id in ScreenId.values)
        if (panel.screens[id] != null) (id: id, art: panel.screens[id]!),
    ];
    total = entries.length;
    for (var i = 0; i < entries.length && !_cancelled; i++) {
      index = i;
      currentLabel = entries[i].id.label;
      notifyListeners();
      final ok = await client.previewScreen(entries[i].id, entries[i].art);
      if (!ok) break; // link gone or unit refused: stop, don't spam
      // Sliced wait so cancel lands within a step, not after it.
      for (var waited = Duration.zero;
          waited < stepDuration && !_cancelled;
          waited += const Duration(milliseconds: 100)) {
        await Future<void>.delayed(const Duration(milliseconds: 100));
      }
    }
    await client.previewClear();
    running = false;
    currentLabel = null;
    notifyListeners();
  }

  void cancel() => _cancelled = true;
}

final panelDemoProvider = ChangeNotifierProvider<PanelDemo>(
  (ref) => PanelDemo(ref.watch(sessionProvider)),
);
