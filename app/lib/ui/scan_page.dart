/// Find & pair. Scans by the panel's service UUID, teaches the 60 s
/// power-on claim window, and offers the simulator (all UI work and the
/// e2e tests run against it).
library;

import 'dart:async';
import 'dart:io' show Platform;

import 'package:flutter/foundation.dart' show kIsWeb;
import 'package:flutter/material.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:permission_handler/permission_handler.dart';

import '../autodim/auto_dim_controller.dart';
import '../ble/ble_transport.dart';
import '../ble/fake_transport.dart';
import '../models/models.dart';
import '../road/road_controller.dart';
import '../state/session.dart';
import '../theme.dart';
import '../waze/waze_controller.dart';
import 'road_offline_actions.dart';
import 'widgets/hud_preview.dart';

class ScanPage extends ConsumerStatefulWidget {
  const ScanPage({super.key});

  @override
  ConsumerState<ScanPage> createState() => _ScanPageState();
}

class _ScanPageState extends ConsumerState<ScanPage> {
  bool _scanning = false;
  List<ScanResult> _results = const [];
  StreamSubscription? _scanSubscription;

  @override
  void dispose() {
    _scanSubscription?.cancel();
    super.dispose();
  }

  Future<void> _startScan() async {
    if (!kIsWeb && Platform.isAndroid) {
      await [Permission.bluetoothScan, Permission.bluetoothConnect].request();
    }
    // The auto-dim watcher shares the one adapter; our stopScan at the end
    // of this foreground scan would silently kill its long-running scan,
    // so hand the radio over explicitly and back when we are done.
    final autoDim = ref.read(autoDimProvider);
    autoDim.setSessionActive(true);
    setState(() => _scanning = true);
    _scanSubscription?.cancel();
    _scanSubscription = FlutterBluePlus.onScanResults.listen((results) {
      setState(() => _results = results);
    });
    try {
      await FlutterBluePlus.startScan(
        withServices: [BleIds.service],
        timeout: const Duration(seconds: 12),
      );
    } catch (_) {
      // Adapter off / unsupported: the copy below explains the simulator.
    }
    if (mounted) setState(() => _scanning = false);
    // Only resume the watcher if no connection attempt took the radio.
    if (ref.read(sessionProvider).phase == SessionPhase.idle) {
      autoDim.setSessionActive(false);
    }
  }

  Future<void> _connect(Transport2 target) async {
    // A scan still running competes with the connection for the radio.
    // Only touch the adapter if we actually started one — the simulator
    // path must not reach for the platform at all.
    if (_scanning) {
      try {
        await FlutterBluePlus.stopScan();
      } catch (_) {}
      if (mounted) setState(() => _scanning = false);
    }
    final session = ref.read(sessionProvider);
    final ok = await session.start(target.build());
    if (ok && target.remoteId != null) await rememberDevice(target.remoteId);
    if (!ok && mounted) {
      final refused = session.phase == SessionPhase.refused;
      ScaffoldMessenger.of(context).showSnackBar(SnackBar(
        content: Text(refused
            ? 'This panel belongs to another phone. Hold its button for '
                '3 seconds to open the re-pairing window, then try again.'
            : "Couldn't reach the panel. It may be busy with its detector; "
                'give it a moment and retry.'),
      ));
    }
  }

  @override
  Widget build(BuildContext context) {
    final session = ref.watch(sessionProvider);
    final phase = session.phase;
    final busyPhase = phase == SessionPhase.connecting ||
        phase == SessionPhase.bonding ||
        phase == SessionPhase.handshaking ||
        phase == SessionPhase.syncing;
    return Scaffold(
      body: SafeArea(
        child: ListView(
          padding: const EdgeInsets.all(20),
          children: [
            const SizedBox(height: 24),
            Center(
              child: ConstrainedBox(
                constraints: const BoxConstraints(maxWidth: 320),
                child: const HudPreview(
                  link: LinkState.scanning,
                  silent: false,
                  alert: null,
                  radarStyle: RadarStyle.ping,
                  radar: Rgb(0x28, 0xDC, 0x5A),
                  bandColors: {},
                ),
              ),
            ),
            const SizedBox(height: 20),
            Text(
              busyPhase ? 'Saying hello…' : 'Meet your panel',
              textAlign: TextAlign.center,
              style: const TextStyle(fontSize: 24, fontWeight: FontWeight.w800),
            ),
            const SizedBox(height: 6),
            Text(
              switch (phase) {
                SessionPhase.connecting => 'Connecting…',
                SessionPhase.bonding =>
                  'Pairing — check the system prompt on this phone.',
                SessionPhase.handshaking || SessionPhase.syncing =>
                  'Linked! Fetching its settings (it may be mid-chat with '
                      'the detector, this can take a moment).',
                SessionPhase.refused =>
                  'This panel belongs to another phone. Hold its button '
                      'for 3 seconds to open re-pairing.',
                _ => "It's sitting on the dash. Let's introduce it "
                    'to this phone.',
              },
              textAlign: TextAlign.center,
              style: const TextStyle(color: R8wColors.muted),
            ),
            const SizedBox(height: 24),
            if (!busyPhase)
              FilledButton(
                onPressed: _scanning ? null : _startScan,
                child: Text(_scanning ? 'Scanning…' : 'Find my panel'),
              ),
            const SizedBox(height: 12),
            for (final result in _results)
              Card(
                child: ListTile(
                  title: Text(result.advertisementData.advName.isEmpty
                      ? '(unnamed panel)'
                      : result.advertisementData.advName),
                  subtitle: Text('signal ${result.rssi} dBm'),
                  trailing: const Icon(Icons.chevron_right),
                  onTap: busyPhase
                      ? null
                      : () => _connect(Transport2.ble(result.device)),
                ),
              ),
            const SizedBox(height: 20),
            const Text(
              'New panels listen for a phone for one minute after '
              'power-on, then go quiet. Missed it? Power-cycle the panel, '
              'or hold its button for 3 seconds.',
              textAlign: TextAlign.center,
              style: TextStyle(color: R8wColors.faint, fontSize: 13),
            ),
            const SizedBox(height: 8),
            const Text(
              'Bluetooth is only used to talk to your panel. Location '
              'stays on the phone for auto-dim, the posted speed-limit '
              'plate (OpenStreetMap), and — if Waze alerts are on — a '
              'nearby-report lookup through WzSabre.',
              textAlign: TextAlign.center,
              style: TextStyle(color: R8wColors.faint, fontSize: 13),
            ),
            const SizedBox(height: 20),
            Center(
              child: TextButton(
                onPressed: busyPhase
                    ? null
                    : () => _connect(Transport2.simulator()),
                child: const Text('Use a simulated panel'),
              ),
            ),
            const SizedBox(height: 16),
            _autoDimCard(),
            const SizedBox(height: 12),
            _roadCard(),
            const SizedBox(height: 12),
            _wazeCard(),
          ],
        ),
      ),
    );
  }

  /// The auto-dim relay's home: the toggle plus a running narration of
  /// what it is doing, visible without connecting (which is exactly when
  /// the relay matters — it works while this app just sits in a pocket).
  Widget _autoDimCard() {
    final autoDim = ref.watch(autoDimProvider);
    return Card(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          SwitchListTile(
            title: const Text('Auto-dim relay'),
            subtitle: Text(autoDim.status),
            value: autoDim.enabled,
            onChanged: (on) => autoDim.setEnabled(on),
          ),
          if (autoDim.enabled && autoDim.log.isNotEmpty)
            Padding(
              padding: const EdgeInsets.fromLTRB(16, 0, 16, 12),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  for (final line in autoDim.log.take(3))
                    Text(line,
                        style: const TextStyle(
                            color: R8wColors.faint, fontSize: 12)),
                ],
              ),
            ),
          if (!autoDim.enabled)
            const Padding(
              padding: EdgeInsets.fromLTRB(16, 0, 16, 12),
              child: Text(
                'When on, the phone quietly listens for your panel and '
                'sends it the time and sunset/sunrise each time it powers '
                'on, so it runs bright by day and dim by night.',
                style: TextStyle(color: R8wColors.faint, fontSize: 12),
              ),
            ),
        ],
      ),
    );
  }

  Widget _roadCard() {
    final road = ref.watch(roadProvider);
    return Card(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          SwitchListTile(
            title: const Text('Posted speed limit'),
            subtitle: Text(road.status),
            value: road.enabled,
            onChanged: (on) => road.setEnabled(on),
          ),
          RoadOfflineActions(road: road),
        ],
      ),
    );
  }

  Widget _wazeCard() {
    final waze = ref.watch(wazeProvider);
    return Card(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          SwitchListTile(
            title: const Text('Waze alerts'),
            subtitle: Text(waze.status),
            value: waze.enabled,
            onChanged: (on) => waze.setEnabled(on),
          ),
          Padding(
            padding: const EdgeInsets.fromLTRB(16, 0, 16, 12),
            child: Text(
              waze.enabled
                  ? 'While the panel is linked, nearby reports come from '
                      'WzSabre on this phone. One report owns the HUD for '
                      '90 s, then clears. Off by default.'
                  : 'When on, the phone asks WzSabre for nearby police / '
                      'camera / crash reports and paints them on the HUD '
                      'while you are connected. Install WzSabre on this '
                      'Pixel first. Off by default.',
              style: const TextStyle(color: R8wColors.faint, fontSize: 12),
            ),
          ),
        ],
      ),
    );
  }
}

/// Small factory so the page can defer transport construction until tapped.
class Transport2 {
  final String? remoteId;
  final dynamic Function() build;
  Transport2._(this.remoteId, this.build);

  factory Transport2.ble(BluetoothDevice device) =>
      Transport2._(device.remoteId.str, () => BleTransport(device));

  factory Transport2.simulator() =>
      Transport2._(null, () => FakeTransport(scriptedDrive: true));
}
