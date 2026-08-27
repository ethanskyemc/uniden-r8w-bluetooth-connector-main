/// The live dashboard: a mirror of what the panel shows right now (same
/// arbitration rules as the firmware), the current alert with its strength
/// meter, a mode quick-toggle, and the activity feed.
library;

import 'package:flutter/material.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../models/models.dart';
import '../models/screen_defaults.dart';
import '../road/road_controller.dart';
import '../state/config_controller.dart';
import '../state/session.dart';
import '../theme.dart';
import '../waze/waze_controller.dart';
import 'widgets/led_grid.dart';

class DashboardPage extends ConsumerWidget {
  const DashboardPage({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final session = ref.watch(sessionProvider);
    final configController = ref.watch(configControllerProvider);
    final waze = ref.watch(wazeProvider);
    final road = ref.watch(roadProvider);
    final dashboard = session.dashboard;
    final config = session.config;
    final panel = session.panel;

    // session.dashboard.alerts already holds only the visible alerts.
    final displayed = AlertsEvent(dashboard.alerts).displayed;
    final (rows, color, strength, caption) =
        _mirror(dashboard, displayed, config, panel);

    return Scaffold(
      appBar: AppBar(
        title: const Text('Panel'),
        actions: [
          Padding(
            padding: const EdgeInsets.only(right: 16),
            child: Chip(
              avatar: Icon(Icons.circle, size: 10, color: _linkColor(dashboard.link)),
              label: Text(dashboard.link.name),
              backgroundColor: R8wColors.surface2,
              side: BorderSide.none,
            ),
          ),
        ],
      ),
      body: ListView(
        padding: const EdgeInsets.symmetric(horizontal: 16),
        children: [
          if (session.busy)
            const _BusyBanner(),
          Card(
            child: Padding(
              padding: const EdgeInsets.all(16),
              child: Column(
                children: [
                  Center(
                    child: LedGrid(
                      rows: rows,
                      color: color,
                      strength: strength,
                      cellSize: 24,
                    ),
                  ),
                  const SizedBox(height: 8),
                  Text(caption,
                      style: const TextStyle(
                          color: R8wColors.faint, fontSize: 12)),
                ],
              ),
            ),
          ),
          Card(
            child: ListTile(
              leading: _BandChip(displayed?.band),
              title: Text(displayed == null
                  ? 'All clear'
                  : '${displayed.band.wire} band'
                      '${displayed.direction == "0" ? "" : " — ${_directionLabel(displayed.direction)}"}'),
              subtitle: displayed == null
                  ? const Text('Watching quietly. The panel wears its '
                      'idle face.')
                  : _StrengthMeter(displayed.strength,
                      _bandUiColor(displayed.band)),
            ),
          ),
          if (road.enabled)
            Card(
              child: ListTile(
                leading: Icon(
                  Icons.speed,
                  color: R8wColors.accent,
                ),
                title: Text(road.lastLimit?.label ?? 'Speed limit --'),
                subtitle: Text(road.status,
                    style: const TextStyle(color: R8wColors.faint)),
              ),
            ),
          if (waze.enabled)
            Card(
              child: ListTile(
                leading: Icon(
                  waze.hudText == null
                      ? Icons.alt_route
                      : Icons.local_police_outlined,
                  color: R8wColors.accent,
                ),
                title: Text(waze.hudText ?? 'No Waze reports nearby'),
                subtitle: Text(waze.status,
                    style: const TextStyle(color: R8wColors.faint)),
              ),
            ),
          if (config != null)
            Card(
              child: Padding(
                padding:
                    const EdgeInsets.symmetric(horizontal: 16, vertical: 10),
                child: Row(
                  children: [
                    const Expanded(
                      child: Text('Display mode',
                          style: TextStyle(fontWeight: FontWeight.w700)),
                    ),
                    SegmentedButton<String>(
                      segments: const [
                        ButtonSegment(value: 'normal', label: Text('Normal')),
                        ButtonSegment(value: 'silent', label: Text('Silent')),
                      ],
                      selected: {config.mode},
                      onSelectionChanged: (selection) =>
                          configController.setMode(selection.first),
                    ),
                  ],
                ),
              ),
            ),
          const Padding(
            padding: EdgeInsets.only(left: 6, top: 12, bottom: 4),
            child: Text('Recent activity',
                style: TextStyle(
                    color: R8wColors.faint, fontWeight: FontWeight.w800)),
          ),
          Card(
            child: Column(
              children: [
                for (final entry in dashboard.log.take(8))
                  ListTile(
                    dense: true,
                    visualDensity: VisualDensity.compact,
                    title: Text(entry,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: const TextStyle(
                            color: R8wColors.muted, fontSize: 13.5)),
                  ),
                if (dashboard.log.isEmpty)
                  const ListTile(
                    dense: true,
                    title: Text('Nothing yet — events show up here live.',
                        style: TextStyle(color: R8wColors.faint)),
                  ),
              ],
            ),
          ),
          const SizedBox(height: 24),
        ],
      ),
    );
  }

  (List<String>, Rgb, int?, String) _mirror(
    DashboardState dashboard,
    AlertInfo? displayed,
    PanelConfig? config,
    PanelState? panel,
  ) {
    List<String> artOf(ScreenId id) =>
        panel?.screens[id]?.rows ?? defaultScreenRows[id]!;

    if (displayed != null) {
      final id = switch (displayed.band) {
        Band.k => ScreenId.alertK,
        Band.ka => ScreenId.alertKa,
        Band.x => ScreenId.alertX,
        Band.laser => ScreenId.alertLaser,
        Band.other => ScreenId.alertOther,
      };
      // Direction art replaces the band screen only when exactly one alert
      // is displayed (and never for laser) — the firmware's rule. Two
      // simultaneous Ka hits keep the band screen.
      final directed = displayed.band != Band.laser &&
              displayed.direction != '0' &&
              dashboard.alerts.length == 1
          ? switch (displayed.direction) {
              'F' => ScreenId.directionFront,
              'R' => ScreenId.directionRear,
              _ => ScreenId.directionSide,
            }
          : id;
      // Alert and direction screens draw in the alert's band color unless
      // the screen carries its own override. panel? reports direction
      // screens in a Ka-red placeholder, so preferring it unconditionally
      // would paint a K alert red.
      final bandColor = config?.colors[displayed.band] ?? const Rgb(64, 36, 0);
      final overridden = panel?.screens[directed]?.overridden ?? false;
      final color = overridden
          ? panel!.screens[directed]!.color
          : bandColor;
      return (
        artOf(directed),
        color,
        displayed.strength,
        '${displayed.band.wire} · strength ${displayed.strength} of 8',
      );
    }
    if (config?.mode == 'silent') {
      // Silent keeps one dim corner pixel (row 0, col 9) in the state hue
      // while not connected; connected and idle is a truly dark panel.
      if (dashboard.link == LinkState.connected) {
        return (
          List.filled(6, '..........'),
          const Rgb(0, 0, 0),
          null,
          'silent · every pixel off',
        );
      }
      final hue = switch (dashboard.link) {
        LinkState.scanning => config?.faces[FaceKey.scanning],
        LinkState.connecting => config?.faces[FaceKey.connecting],
        _ => config?.faces[FaceKey.backoff],
      };
      return (
        ['.........#', ...List.filled(5, '..........')],
        hue ?? const Rgb(0, 0, 255),
        null,
        'silent · corner pixel, ${dashboard.link.name}',
      );
    }
    final faceId = switch (dashboard.link) {
      LinkState.scanning => ScreenId.faceScanning,
      LinkState.connecting => ScreenId.faceConnecting,
      LinkState.connected => ScreenId.faceConnected,
      LinkState.backoff => ScreenId.faceBackoff,
    };
    final faceKey = switch (dashboard.link) {
      LinkState.scanning => FaceKey.scanning,
      LinkState.connecting => FaceKey.connecting,
      LinkState.connected => FaceKey.connected,
      LinkState.backoff => FaceKey.backoff,
    };
    return (
      artOf(faceId),
      config?.faces[faceKey] ?? const Rgb(255, 255, 255),
      null,
      'idle · ${dashboard.link.name} face',
    );
  }

  Color _linkColor(LinkState link) => switch (link) {
        LinkState.scanning => R8wColors.scanning,
        LinkState.connecting => R8wColors.connecting,
        LinkState.connected => R8wColors.connected,
        LinkState.backoff => R8wColors.backoff,
      };

  Color _bandUiColor(Band band) => switch (band) {
        Band.x => R8wColors.connected,
        Band.k => R8wColors.connecting,
        Band.ka || Band.laser => R8wColors.backoff,
        Band.other => R8wColors.muted,
      };

  String _directionLabel(String direction) => switch (direction) {
        'F' => 'front',
        'R' => 'rear',
        _ => 'side',
      };
}

class _BandChip extends StatelessWidget {
  final Band? band;
  const _BandChip(this.band);

  @override
  Widget build(BuildContext context) {
    return CircleAvatar(
      backgroundColor: R8wColors.surface2,
      child: Text(
        band?.wire ?? '—',
        style: const TextStyle(
            fontSize: 12, fontWeight: FontWeight.w800, color: R8wColors.ink),
      ),
    );
  }
}

class _StrengthMeter extends StatelessWidget {
  final int strength;
  final Color color;
  const _StrengthMeter(this.strength, this.color);

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.only(top: 8),
      child: Row(
        children: [
          for (var i = 1; i <= 8; i++)
            Expanded(
              child: Container(
                height: 10,
                margin: const EdgeInsets.only(right: 4),
                decoration: BoxDecoration(
                  color: i <= strength ? color : R8wColors.surface2,
                  borderRadius: BorderRadius.circular(4),
                ),
              ),
            ),
        ],
      ),
    );
  }
}

class _BusyBanner extends StatelessWidget {
  const _BusyBanner();

  @override
  Widget build(BuildContext context) {
    return Container(
      margin: const EdgeInsets.only(top: 8),
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 8),
      decoration: BoxDecoration(
        color: R8wColors.accent.withValues(alpha: 0.16),
        borderRadius: BorderRadius.circular(12),
      ),
      child: const Text(
        'unit busy, mid-chat with the detector…',
        style: TextStyle(color: R8wColors.accent, fontWeight: FontWeight.w700),
      ),
    );
  }
}
