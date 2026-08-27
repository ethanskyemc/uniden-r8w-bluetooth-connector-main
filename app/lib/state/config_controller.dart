/// Optimistic settings writes with revert-on-nack, the web page's pattern:
/// the UI updates instantly, failed keys roll back, and remote state is
/// only adopted while no write is in flight.
library;

import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../models/models.dart';
import 'session.dart';

class ConfigController extends ChangeNotifier {
  final Session session;
  int _inflight = 0;
  String? lastError;

  ConfigController(this.session);

  PanelConfig? get config => session.config;

  /// Applies [next] optimistically; reverts only the keys the unit refused.
  /// [from] is the baseline to diff against — callers that already showed
  /// the new value locally (debounced sliders) must pass the pre-mutation
  /// config, or the diff comes out empty and nothing reaches the unit.
  Future<bool> apply(PanelConfig next, {PanelConfig? from}) async {
    final client = session.client;
    final previous = from ?? session.config;
    if (client == null || previous == null) return false;
    final pairs = next.diff(previous);
    if (pairs.isEmpty) return true;
    session.config = next;
    notifyListeners();
    _inflight++;
    try {
      final failed = await client.setValues(pairs);
      if (failed.isNotEmpty) {
        // Refresh from the unit: it holds the truth about what applied.
        session.config = await client.fetchConfig() ?? previous;
        lastError = "The unit didn't confirm ${failed.join(', ')}; reverted";
        notifyListeners();
        return false;
      }
      return true;
    } finally {
      _inflight--;
    }
  }

  Future<bool> setMode(String mode) async {
    final client = session.client;
    final previous = session.config;
    if (client == null || previous == null) return false;
    session.config = previous.copyWith(mode: mode);
    notifyListeners();
    _inflight++;
    try {
      final ok = await client.setMode(mode);
      if (!ok) {
        session.config = previous;
        lastError = "The unit didn't confirm; reverted";
        notifyListeners();
      }
      return ok;
    } finally {
      _inflight--;
    }
  }

  /// Adopt state reported by the unit — only when no write is in flight, so
  /// a slow ack cannot clobber what the user just chose.
  void adoptRemote(PanelConfig remote) {
    if (_inflight > 0) return;
    session.config = remote;
    notifyListeners();
  }
}

final configControllerProvider = ChangeNotifierProvider<ConfigController>(
  (ref) => ConfigController(ref.watch(sessionProvider)),
);
