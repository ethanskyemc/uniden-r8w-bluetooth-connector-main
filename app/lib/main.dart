import 'package:flutter/material.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import 'autodim/auto_dim_controller.dart';
import 'road/road_controller.dart';
import 'state/session.dart';
import 'waze/waze_controller.dart';
import 'theme.dart';
import 'ui/dashboard_page.dart';
import 'ui/gallery_page.dart';
import 'ui/scan_page.dart';
import 'ui/settings_page.dart';

void main() {
  runApp(const ProviderScope(child: R8wApp()));
}

class R8wApp extends StatelessWidget {
  const R8wApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'R8W Panel',
      theme: buildTheme(),
      home: const AppShell(),
    );
  }
}

class AppShell extends ConsumerStatefulWidget {
  const AppShell({super.key});

  @override
  ConsumerState<AppShell> createState() => _AppShellState();
}

class _AppShellState extends ConsumerState<AppShell> {
  int _tab = 0;

  @override
  Widget build(BuildContext context) {
    final session = ref.watch(sessionProvider);
    // The interactive session and the auto-dim watcher share one radio
    // (and the unit accepts one phone): the watcher stands down whenever
    // a session is doing anything.
    ref.listen(sessionProvider, (_, next) {
      final active = next.phase != SessionPhase.idle &&
          next.phase != SessionPhase.lost &&
          next.phase != SessionPhase.refused;
      ref.read(autoDimProvider).setSessionActive(active);
      // Waze rides the interactive session: bind the protocol client
      // while ready so nearby reports can reach the HUD. A dropped
      // link unbinds; the firmware expires a stale strip after 90 s.
      ref.read(wazeProvider).bindClient(
          next.phase == SessionPhase.ready ? next.client : null);
      ref.read(roadProvider).bindClient(
          next.phase == SessionPhase.ready ? next.client : null);
    });
    if (session.phase != SessionPhase.ready) {
      return const ScanPage();
    }
    return Scaffold(
      body: IndexedStack(
        index: _tab,
        children: const [DashboardPage(), GalleryPage(), SettingsPage()],
      ),
      bottomNavigationBar: NavigationBar(
        selectedIndex: _tab,
        onDestinationSelected: (index) => setState(() => _tab = index),
        backgroundColor: R8wColors.surface,
        indicatorColor: R8wColors.accent.withValues(alpha: 0.25),
        destinations: const [
          NavigationDestination(
              icon: Icon(Icons.sentiment_satisfied_alt), label: 'Panel'),
          NavigationDestination(icon: Icon(Icons.grid_on), label: 'Screens'),
          NavigationDestination(icon: Icon(Icons.tune), label: 'Settings'),
        ],
      ),
    );
  }
}
