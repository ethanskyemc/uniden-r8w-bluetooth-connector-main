/// Detector management: enrollment info, quiet-on-connect, and the two-step
/// unpair flow that live-follows re-enrollment.
library;

import 'package:flutter/material.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../models/models.dart';
import '../state/config_controller.dart';
import '../state/session.dart';
import '../theme.dart';

class DetectorPage extends ConsumerStatefulWidget {
  const DetectorPage({super.key});

  @override
  ConsumerState<DetectorPage> createState() => _DetectorPageState();
}

class _DetectorPageState extends ConsumerState<DetectorPage> {
  LinkState? _lastLink;

  @override
  Widget build(BuildContext context) {
    final session = ref.watch(sessionProvider);
    // Re-enrollment arrives as a link event; the enrollment facts behind it
    // only come from info?, so refetch whenever the link moves.
    if (_lastLink != null && _lastLink != session.dashboard.link) {
      Future.microtask(session.refreshInfo);
    }
    _lastLink = session.dashboard.link;
    final configController = ref.watch(configControllerProvider);
    final info = session.deviceInfo;
    final config = session.config;

    return Scaffold(
      appBar: AppBar(title: const Text('Radar detector')),
      body: ListView(
        padding: const EdgeInsets.symmetric(horizontal: 16),
        children: [
          Card(
            child: Column(
              children: [
                ListTile(
                  title: Text(
                      info?.detectorEnrolled == true
                          ? 'Uniden ${info?.detectorModel}'
                          : 'No detector enrolled',
                      style: const TextStyle(
                          fontSize: 17, fontWeight: FontWeight.w800)),
                  subtitle: Text(info?.detectorEnrolled == true
                      ? '${info?.detectorAddr}'
                          '${(info?.detectorFw.isNotEmpty ?? false) ? " · firmware ${info?.detectorFw}" : ""}'
                      : 'The panel is scanning for one.'),
                  trailing: Chip(
                    label: Text(session.dashboard.link.name),
                    backgroundColor: R8wColors.surface2,
                    side: BorderSide.none,
                  ),
                ),
                ListTile(
                  title: const Text('Direction arrows'),
                  subtitle: Text(info?.detectorModel == 'R8'
                      ? 'R8 confirmed: front / rear / side enabled'
                      : 'R8-only; other models never show direction'),
                ),
                if (config != null)
                  SwitchListTile(
                    title: const Text('Quiet detector on connect'),
                    subtitle: const Text(
                        'Zeroes its speaker so the panel does the talking'),
                    value: config.quietConnect,
                    onChanged: (on) => configController
                        .apply(config.copyWith(quietConnect: on)),
                  ),
              ],
            ),
          ),
          const Padding(
            padding: EdgeInsets.only(left: 6, top: 16, bottom: 4),
            child: Text('Danger zone',
                style: TextStyle(
                    color: R8wColors.faint, fontWeight: FontWeight.w800)),
          ),
          Card(
            child: Padding(
              padding: const EdgeInsets.all(16),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  const Text(
                    'Unpairing makes the panel forget this detector and '
                    "scan for a new one. It'll wear its searching face "
                    'until one is enrolled.',
                    style: TextStyle(color: R8wColors.muted, fontSize: 13.5),
                  ),
                  const SizedBox(height: 12),
                  FilledButton(
                    style: FilledButton.styleFrom(
                        backgroundColor: const Color(0xFF6E3038),
                        foregroundColor: const Color(0xFFF6D7DB)),
                    onPressed: () => _confirmUnpair(context, ref),
                    child: const Text('Unpair detector…'),
                  ),
                ],
              ),
            ),
          ),
        ],
      ),
    );
  }

  Future<void> _confirmUnpair(BuildContext context, WidgetRef ref) async {
    final messenger = ScaffoldMessenger.of(context);
    final yes = await showModalBottomSheet<bool>(
      context: context,
      backgroundColor: R8wColors.surface2,
      shape: const RoundedRectangleBorder(
          borderRadius: BorderRadius.vertical(top: Radius.circular(24))),
      builder: (context) => Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            const Text('Really unpair the detector?',
                style: TextStyle(fontSize: 17, fontWeight: FontWeight.w800)),
            const SizedBox(height: 6),
            const Text(
              'The panel forgets it immediately and starts scanning. The '
              'first supported detector it finds becomes the new one.',
              style: TextStyle(color: R8wColors.muted),
            ),
            const SizedBox(height: 16),
            FilledButton(
              style: FilledButton.styleFrom(
                  backgroundColor: const Color(0xFF6E3038),
                  foregroundColor: const Color(0xFFF6D7DB)),
              onPressed: () => Navigator.pop(context, true),
              child: const Text('Yes, unpair it'),
            ),
            const SizedBox(height: 8),
            OutlinedButton(
              onPressed: () => Navigator.pop(context, false),
              child: const Text('Keep it'),
            ),
          ],
        ),
      ),
    );
    if (yes != true) return;
    final session = ref.read(sessionProvider);
    final ok = await session.client?.unpairDetector() ?? false;
    await session.refreshInfo();
    messenger.showSnackBar(SnackBar(
      content: Text(ok
          ? 'Unpaired. The panel is looking for a detector'
          : "The unit couldn't unpair; nothing changed"),
    ));
  }
}
