/// The one session state machine every screen keys off, plus the Riverpod
/// wiring. A session owns a Transport + R8wClient, runs the handshake
/// (ping x8 @2s, then config x4 @4s — the unit answers late while it is
/// mid-connect to its detector), and feeds the live dashboard.
library;

import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../autodim/clock_payload.dart';
import '../ble/fake_transport.dart';
import '../ble/transport.dart';
import '../models/models.dart';
import '../protocol/client.dart';

enum SessionPhase {
  idle,
  scanning,
  connecting,
  bonding,
  handshaking,
  syncing,
  ready,
  lost,
  refused, // paired to another phone / window closed
}

class DashboardState {
  final LinkState link;
  final List<AlertInfo> alerts;
  final List<String> log;
  const DashboardState(this.link, this.alerts, this.log);

  DashboardState copyWith(
          {LinkState? link, List<AlertInfo>? alerts, List<String>? log}) =>
      DashboardState(link ?? this.link, alerts ?? this.alerts, log ?? this.log);
}

class Session extends ChangeNotifier {
  bool _disposed = false;
  Transport? transport;
  R8wClient? client;
  SessionPhase phase = SessionPhase.idle;
  bool busy = false; // "unit busy…" banner
  PanelConfig? config;
  PanelState? panel;
  DeviceInfo? deviceInfo;

  /// The unit's verdict from the handshake's clock relay (null when the
  /// firmware predates the clock, or the relay never got an answer).
  ClockAck? clockAck;
  DashboardState dashboard =
      const DashboardState(LinkState.scanning, [], []);
  final _eventSubscriptions = <StreamSubscription>[];

  bool get isSimulator => transport is FakeTransport;

  /// Provider teardown calls stop() after the notifier is disposed; late
  /// async completions must not notify a dead ChangeNotifier.
  void _notify() {
    if (!_disposed) notifyListeners();
  }

  @override
  void dispose() {
    _disposed = true;
    super.dispose();
  }

  void _setPhase(SessionPhase next) {
    // `refused` is a diagnosis, not a step: once the first-phone lock has
    // dropped us, nothing that follows (the handshake we start anyway, its
    // failed writes, the ping timeout) may overwrite the one message that
    // tells the user how to recover. Only an explicit stop()/new attempt,
    // which resets to idle, clears it.
    if (phase == SessionPhase.refused && next != SessionPhase.idle) return;
    phase = next;
    _notify();
  }

  Future<bool> start(Transport nextTransport) async {
    await stop();
    transport = nextTransport;
    final c = R8wClient(nextTransport);
    client = c;
    c.onBusy = () {
      busy = true;
      _notify();
    };
    _eventSubscriptions.add(nextTransport.states.listen((s) {
      switch (s) {
        case TransportState.connecting:
          _setPhase(SessionPhase.connecting);
        case TransportState.bonding:
          _setPhase(SessionPhase.bonding);
        case TransportState.disconnected:
          if (phase == SessionPhase.bonding ||
              phase == SessionPhase.handshaking) {
            // Dropped during/right after pairing: almost always the
            // first-phone lock refusing us.
            _setPhase(SessionPhase.refused);
          } else if (phase != SessionPhase.idle) {
            _setPhase(SessionPhase.lost);
          }
        case TransportState.connected:
          break;
      }
    }));

    try {
      await nextTransport.connect();
    } catch (_) {
      await _abandon();
      return false;
    }
    // A drop during connect/bonding (the first-phone lock refusing us, or a
    // plain failure) already diagnosed itself; don't handshake into the void.
    if (phase == SessionPhase.refused || phase == SessionPhase.lost) {
      await _abandon();
      return false;
    }
    _setPhase(SessionPhase.handshaking);
    final pong = await c.ping();
    if (pong == null) {
      await _abandon();
      return false;
    }
    _setPhase(SessionPhase.syncing);
    config = await c.fetchConfig();
    panel = await c.fetchPanel();
    deviceInfo = await c.info();
    if (config == null || panel == null) {
      await _abandon();
      return false;
    }
    // Hand the unit the wall clock while we're here: it has no RTC, and
    // day/night brightness hangs off it. Best-effort — an older firmware
    // answers "unknown command" and the session carries on.
    final clock = buildClockPayload(DateTime.now(),
        latitude: LocationCache.latitude, longitude: LocationCache.longitude);
    clockAck = await c.syncClock(
        clock.nowMin, clock.sunriseMin, clock.sunsetMin);
    _listenEvents(c);
    await c.setEvents(true);
    // The link can die during any of the awaits above; the transport
    // listener already moved us out of syncing. Never promote a dead
    // link to ready — the dashboard would sit on frozen data.
    if (phase != SessionPhase.syncing) {
      await _abandon();
      return false;
    }
    busy = false;
    if (deviceInfo != null) {
      dashboard = dashboard.copyWith(link: deviceInfo!.link);
    }
    _setPhase(SessionPhase.ready);
    return true;
  }

  /// Give up on this attempt: close the link (an occupied connection stops
  /// the unit advertising, so leaving it open would hide the panel from the
  /// next attempt) while keeping whatever diagnosis the phase already holds.
  Future<void> _abandon() async {
    final diagnosis =
        phase == SessionPhase.refused ? SessionPhase.refused : SessionPhase.lost;
    busy = false;
    await stop();
    phase = diagnosis;
    _notify();
  }

  void _listenEvents(R8wClient c) {
    _eventSubscriptions.add(c.events.listen((event) {
      switch (event) {
        case LinkEvent(:final link):
          if (link != dashboard.link) {
            dashboard = dashboard.copyWith(
                link: link, log: _logged('link: ${link.name}'));
          }
        case AlertsEvent(:final alerts):
          final shown = alerts.where((a) => !a.muted).toList();
          final labels = shown
              .map((a) => '${a.band.wire} ${a.strength}/8'
                  '${a.direction == "0" ? "" : " ${a.direction}"}')
              .join(', ');
          dashboard = dashboard.copyWith(
            alerts: shown,
            log: _logged(shown.isEmpty ? 'alerts (all muted)' : labels),
          );
        case ClearEvent():
          if (dashboard.alerts.isNotEmpty) {
            dashboard =
                dashboard.copyWith(alerts: const [], log: _logged('all clear'));
          }
      }
      _notify();
    }));
    _eventSubscriptions.add(c.deviceLog.listen((line) {
      dashboard = dashboard.copyWith(log: _logged(line));
      _notify();
    }));
  }

  List<String> _logged(String entry) {
    final next = [entry, ...dashboard.log];
    return next.length > 200 ? next.sublist(0, 200) : next;
  }

  Future<void> refreshInfo() async {
    final c = client;
    if (c == null) return;
    deviceInfo = await c.info();
    _notify();
  }

  Future<void> refreshPanel() async {
    final c = client;
    if (c == null) return;
    panel = await c.fetchPanel();
    _notify();
  }

  Future<void> stop() async {
    for (final s in _eventSubscriptions) {
      await s.cancel();
    }
    _eventSubscriptions.clear();
    await client?.dispose();
    await transport?.disconnect();
    client = null;
    transport = null;
    config = null;
    panel = null;
    deviceInfo = null;
    clockAck = null;
    phase = SessionPhase.idle;
    _notify();
  }
}

final sessionProvider = ChangeNotifierProvider<Session>((ref) {
  final session = Session();
  ref.onDispose(session.stop);
  return session;
});

final knownDeviceProvider = FutureProvider<String?>((ref) async {
  final prefs = await SharedPreferences.getInstance();
  return prefs.getString('known_device');
});

Future<void> rememberDevice(String? remoteId) async {
  final prefs = await SharedPreferences.getInstance();
  if (remoteId == null) {
    await prefs.remove('known_device');
  } else {
    await prefs.setString('known_device', remoteId);
  }
}
