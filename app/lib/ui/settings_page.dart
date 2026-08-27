/// Grouped settings, all optimistic-with-revert through ConfigController:
/// display, faces, bands, K-band manners, blips, and the detector page.
library;

import 'dart:async';

import 'package:flex_color_picker/flex_color_picker.dart';
import 'package:flutter/material.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../autodim/auto_dim_controller.dart';
import '../models/models.dart';
import '../road/road_controller.dart';
import '../state/config_controller.dart';
import '../state/session.dart';
import '../theme.dart';
import '../waze/waze_controller.dart';
import 'detector_page.dart';
import 'road_offline_actions.dart';

class SettingsPage extends ConsumerStatefulWidget {
  const SettingsPage({super.key});

  @override
  ConsumerState<SettingsPage> createState() => _SettingsPageState();
}

class _SettingsPageState extends ConsumerState<SettingsPage> {
  Timer? _sliderDebounce;
  Timer? _previewDebounce;
  bool _previewSent = false;

  PanelConfig? _debounceBaseline;

  void _applyDebounced(PanelConfig next) {
    // The slider fires continuously; show every value immediately but give
    // the unit one write per pause. The baseline is captured BEFORE the
    // local mutation: apply() diffs against session.config, so writing
    // there first would make the diff empty and silently send nothing.
    final session = ref.read(sessionProvider);
    _debounceBaseline ??= session.config;
    session.config = next;
    setState(() {});
    _sliderDebounce?.cancel();
    _sliderDebounce = Timer(const Duration(milliseconds: 300), () {
      final baseline = _debounceBaseline;
      _debounceBaseline = null;
      if (baseline == null) return;
      ref.read(configControllerProvider).apply(next, from: baseline);
    });
  }

  Future<void> _apply(PanelConfig next) async {
    final ok = await ref.read(configControllerProvider).apply(next);
    if (!ok && mounted) {
      final error = ref.read(configControllerProvider).lastError;
      ScaffoldMessenger.of(context)
          .showSnackBar(SnackBar(content: Text(error ?? 'Write failed')));
    }
  }

  @override
  void dispose() {
    _sliderDebounce?.cancel();
    _previewDebounce?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final session = ref.watch(sessionProvider);
    ref.watch(configControllerProvider);
    final config = session.config;
    if (config == null) {
      return const Scaffold(body: Center(child: CircularProgressIndicator()));
    }

    return Scaffold(
      appBar: AppBar(title: const Text('Settings')),
      body: ListView(
        padding: const EdgeInsets.symmetric(horizontal: 16),
        children: [
          _group('Display'),
          Card(
            child: Column(
              children: [
                ListTile(
                  title: const Text('Face brightness'),
                  subtitle: Slider(
                    min: 1,
                    max: 255,
                    value: config.faceLevel.toDouble().clamp(1, 255),
                    onChanged: (v) => _applyDebounced(
                        config.copyWith(faceLevel: v.round())),
                  ),
                  trailing: Text('${config.faceLevel}',
                      style: const TextStyle(fontWeight: FontWeight.w800)),
                ),
                SwitchListTile(
                  title: const Text('Connected face bobs'),
                  subtitle:
                      const Text('A gentle one-row breathe while idle'),
                  value: config.bobMs >= 2,
                  onChanged: (on) =>
                      _apply(config.copyWith(bobMs: on ? 1432 : 0)),
                ),
                _colorRow(
                  'Radar ping',
                  config.radar,
                  (rgb) => _apply(config.copyWith(radar: rgb)),
                ),
              ],
            ),
          ),
          _group('Day & night'),
          Card(
            child: Column(
              children: [
                ListTile(
                  title: const Text('Night brightness'),
                  subtitle: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      const Text(
                          'Between sunset and sunrise the whole panel dims '
                          'to this level; daytime is always full.'),
                      Slider(
                        min: 1,
                        max: 100,
                        value: config.nightPct.toDouble().clamp(1, 100),
                        onChanged: (v) => _applyDebounced(
                            config.copyWith(nightPct: v.round())),
                      ),
                    ],
                  ),
                  trailing: Text('${config.nightPct}%',
                      style: const TextStyle(
                          fontWeight: FontWeight.w800,
                          color: R8wColors.accent)),
                ),
                ListTile(
                  title: const Text('Panel clock'),
                  subtitle: Text(_clockWords(session)),
                ),
                _autoDimTile(),
              ],
            ),
          ),
          _group('HUD extras'),
          Card(
            child: Column(
              children: [
                _roadTile(),
                _wazeTile(),
              ],
            ),
          ),
          _group('Faces'),
          Card(
            child: Column(
              children: [
                for (final face in FaceKey.values)
                  _colorRow(
                    _faceLabel(face),
                    config.faces[face]!,
                    (rgb) => _apply(config.copyWith(
                        faces: {...config.faces, face: rgb})),
                    previewId: _faceScreen(face),
                  ),
              ],
            ),
          ),
          _group('Bands'),
          Card(
            child: Column(
              children: [
                for (final band in [Band.ka, Band.k, Band.x, Band.other])
                  ListTile(
                    leading: _swatchButton(
                      config.colors[band]!,
                      (rgb) => _apply(config.copyWith(
                          colors: {...config.colors, band: rgb})),
                      previewId: _bandScreen(band),
                    ),
                    title: Text('${band.wire} band'),
                    trailing: Switch(
                      value: config.bands[band]!,
                      onChanged: (on) => _apply(config.copyWith(
                          bands: {...config.bands, band: on})),
                    ),
                  ),
                ListTile(
                  leading: _swatchButton(
                    config.colors[Band.laser]!,
                    (rgb) => _apply(config.copyWith(
                        colors: {...config.colors, Band.laser: rgb})),
                    previewId: ScreenId.alertLaser,
                  ),
                  title: const Text('Laser (always shows)'),
                  subtitle: const Text("Safety rule: can't be hidden"),
                  trailing: const Switch(value: true, onChanged: null),
                ),
              ],
            ),
          ),
          _group('K-band manners'),
          Card(
            child: ListTile(
              title: const Text('Hold new K signals'),
              subtitle: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  const Text(
                      "Waits for the detector's mute call before showing "
                      'anything, so blind-spot radar never flashes.'),
                  Slider(
                    min: 0,
                    max: 2000,
                    divisions: 20,
                    value: config.kConfirmMs.toDouble().clamp(0, 2000),
                    onChanged: (v) => _applyDebounced(
                        config.copyWith(kConfirmMs: v.round())),
                  ),
                ],
              ),
              trailing: Text(
                  config.kConfirmMs == 0 ? 'off' : '${config.kConfirmMs} ms',
                  style: const TextStyle(
                      fontWeight: FontWeight.w800, color: R8wColors.accent)),
            ),
          ),
          _group('New-signal blips'),
          Card(
            child: Column(
              children: [
                SwitchListTile(
                  title: const Text('Ka blip'),
                  subtitle: const Text(
                      'Top half flashes red, once per new signal'),
                  value: config.blipKa,
                  onChanged: (on) => _apply(config.copyWith(blipKa: on)),
                ),
                SwitchListTile(
                  title: const Text('K blip'),
                  subtitle: const Text('Top row flashes amber'),
                  value: config.blipK,
                  onChanged: (on) => _apply(config.copyWith(blipK: on)),
                ),
              ],
            ),
          ),
          _group('Hardware'),
          Card(
            child: Column(
              children: [
                ListTile(
                  title: const Text('Radar detector'),
                  subtitle: Text(session.deviceInfo?.detectorEnrolled == true
                      ? 'Uniden ${session.deviceInfo?.detectorModel ?? "?"} · '
                          '${session.dashboard.link.name}'
                      : 'none enrolled'),
                  trailing: const Icon(Icons.chevron_right),
                  onTap: () => Navigator.of(context).push(MaterialPageRoute(
                      builder: (_) => const DetectorPage())),
                ),
                ListTile(
                  title: const Text('Disconnect'),
                  subtitle: Text(session.isSimulator
                      ? 'Leave the simulated panel'
                      : 'Back to the scan screen'),
                  onTap: () => ref.read(sessionProvider).stop(),
                ),
              ],
            ),
          ),
          const SizedBox(height: 24),
        ],
      ),
    );
  }

  Widget _group(String label) => Padding(
        padding: const EdgeInsets.only(left: 6, top: 16, bottom: 4),
        child: Text(label,
            style: const TextStyle(
                color: R8wColors.faint, fontWeight: FontWeight.w800)),
      );

  String _clockWords(Session session) {
    final ack = session.clockAck;
    if (ack == null) {
      return 'Not synced this session — the panel treats the day as '
          'daytime until a phone relays the time.';
    }
    String hhmm(int m) => '${(m ~/ 60).toString().padLeft(2, '0')}:'
        '${(m % 60).toString().padLeft(2, '0')}';
    return ack.night
        ? 'Synced — night mode now, full brightness at ${hhmm(ack.sunriseMin)}.'
        : 'Synced — day mode now, dims at ${hhmm(ack.sunsetMin)}.';
  }

  Widget _autoDimTile() {
    final autoDim = ref.watch(autoDimProvider);
    return SwitchListTile(
      title: const Text('Auto-dim relay'),
      subtitle: Text(autoDim.status),
      value: autoDim.enabled,
      onChanged: (on) => autoDim.setEnabled(on),
    );
  }

  Widget _roadTile() {
    final road = ref.watch(roadProvider);
    return Column(
      children: [
        SwitchListTile(
          title: const Text('Posted speed limit'),
          subtitle: Text(road.status),
          value: road.enabled,
          onChanged: (on) => road.setEnabled(on),
        ),
        RoadOfflineActions(road: road),
      ],
    );
  }

  Widget _wazeTile() {
    final waze = ref.watch(wazeProvider);
    return SwitchListTile(
      title: const Text('Waze alerts'),
      subtitle: Text(waze.status),
      value: waze.enabled,
      onChanged: (on) => waze.setEnabled(on),
    );
  }

  ScreenId _faceScreen(FaceKey face) => switch (face) {
        FaceKey.scanning => ScreenId.faceScanning,
        FaceKey.connecting => ScreenId.faceConnecting,
        // The fresh-connect green wears the same art as settled connected.
        FaceKey.connectedNew => ScreenId.faceConnected,
        FaceKey.connected => ScreenId.faceConnected,
        FaceKey.backoff => ScreenId.faceBackoff,
      };

  ScreenId _bandScreen(Band band) => switch (band) {
        Band.x => ScreenId.alertX,
        Band.k => ScreenId.alertK,
        Band.ka => ScreenId.alertKa,
        Band.laser => ScreenId.alertLaser,
        Band.other => ScreenId.alertOther,
      };

  String _faceLabel(FaceKey face) => switch (face) {
        FaceKey.scanning => 'Scanning',
        FaceKey.connecting => 'Connecting',
        FaceKey.connectedNew => 'Fresh connect (first 5 s)',
        FaceKey.connected => 'Connected, settled',
        FaceKey.backoff => 'Backoff / fault',
      };

  Widget _colorRow(String label, Rgb color, void Function(Rgb) onChanged,
          {ScreenId? previewId}) =>
      ListTile(
        title: Text(label),
        trailing: _swatchButton(color, onChanged, previewId: previewId),
      );

  Widget _swatchButton(Rgb color, void Function(Rgb) onChanged,
          {ScreenId? previewId}) =>
      InkWell(
        onTap: () => _pickColor(color, onChanged, previewId: previewId),
        child: Container(
          width: 30,
          height: 30,
          decoration: BoxDecoration(
            color: boost(color.r, color.g, color.b),
            borderRadius: BorderRadius.circular(10),
            border: Border.all(color: R8wColors.line, width: 2),
          ),
        ),
      );

  /// While the wheel is open the panel itself tries the color on: each
  /// change previews [previewId]'s current art in the candidate color
  /// (volatile — the firmware expires it on its own), and closing the
  /// dialog always clears the preview, chosen or not.
  void _previewColor(ScreenId id, Color candidate) {
    _previewDebounce?.cancel();
    _previewDebounce = Timer(const Duration(milliseconds: 200), () {
      final session = ref.read(sessionProvider);
      final art = session.panel?.screens[id];
      final client = session.client;
      if (art == null || client == null) return;
      _previewSent = true;
      client.previewScreen(
          id,
          art.withColor(Rgb((candidate.r * 255).round(),
              (candidate.g * 255).round(), (candidate.b * 255).round())));
    });
  }

  Future<void> _pickColor(Rgb current, void Function(Rgb) onChanged,
      {ScreenId? previewId}) async {
    var chosen = Color.fromARGB(255, current.r, current.g, current.b);
    _previewSent = false;
    final ok = await showDialog<bool>(
      context: context,
      builder: (context) => AlertDialog(
        backgroundColor: R8wColors.surface,
        content: SingleChildScrollView(
          child: ColorPicker(
            color: chosen,
            onColorChanged: (c) {
              chosen = c;
              if (previewId != null) _previewColor(previewId, c);
            },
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
    _previewDebounce?.cancel();
    if (_previewSent) {
      _previewSent = false;
      ref.read(sessionProvider).client?.previewClear();
    }
    if (ok == true) {
      onChanged(Rgb((chosen.r * 255).round(), (chosen.g * 255).round(),
          (chosen.b * 255).round()));
    }
  }
}
