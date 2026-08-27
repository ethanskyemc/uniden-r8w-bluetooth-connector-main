/// End-to-end through the whole app stack — widgets, providers, client,
/// codec, transport — against the in-process simulator device: pair, watch
/// the live dashboard, change settings, switch idle animation, unpair
/// the detector. This is the app-side counterpart of tools/host-e2e.
library;

import 'package:flutter/material.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/ble/fake_transport.dart';
import 'package:r8w_panel/main.dart';
import 'package:r8w_panel/models/models.dart';
import 'package:r8w_panel/state/session.dart';
import 'package:r8w_panel/ui/dashboard_page.dart';
import 'package:r8w_panel/ui/settings_page.dart';
import 'package:r8w_panel/ui/widgets/hud_preview.dart';

/// Bounded settle: the simulator's periodic drive timer means the tree
/// never fully quiesces, so pumpAndSettle would spin for its full timeout.
Future<void> settle(WidgetTester tester) async {
  for (var i = 0; i < 4; i++) {
    await tester.pump(const Duration(milliseconds: 150));
  }
}

Future<(FakeTransport, Session)> pairSimulator(WidgetTester tester) async {
  await tester.pumpWidget(const ProviderScope(child: R8wApp()));
  expect(find.text('Meet your panel'), findsOneWidget);

  // The scan page is a long ListView; the HUD mock can push the
  // simulator affordance below the first cache extent.
  final sim = find.text('Use a simulated panel');
  await scrollTo(tester, sim, find.byType(Scrollable).first);
  await tester.tap(sim.hitTestable());
  await tester.pump(const Duration(milliseconds: 200));
  await tester.pump(const Duration(milliseconds: 200));
  await tester.pump(const Duration(milliseconds: 500));

  final element = tester.element(find.byType(NavigationBar));
  final container = ProviderScope.containerOf(element, listen: false);
  final session = container.read(sessionProvider);
  expect(session.phase, SessionPhase.ready);
  return (session.transport as FakeTransport, session);
}

Future<void> tearDownApp(WidgetTester tester, Session session) async {
  // runAsync: stop() finishes teardown on the real event loop — under the
  // fake-async clock its microtask chain wedges partway through.
  await tester.runAsync(session.stop);
  await tester.pump(const Duration(seconds: 5)); // flush any straggler
  await tester.pumpWidget(const SizedBox());
}

Finder scrollableIn(Type page) => find
    .descendant(of: find.byType(page), matching: find.byType(Scrollable))
    .first;

/// Bounded scroll-into-view (scrollUntilVisible calls pumpAndSettle
/// internally, which never returns while the drive timer runs).
Future<void> scrollTo(
    WidgetTester tester, Finder target, Finder scrollable) async {
  for (var i = 0; i < 30; i++) {
    if (tester.any(target.hitTestable())) return;
    await tester.drag(scrollable, const Offset(0, -150));
    await tester.pump(const Duration(milliseconds: 50));
  }
}

void main() {
  testWidgets('pair, watch the live drive, quick-toggle the mode',
      (tester) async {
    final (fake, session) = await pairSimulator(tester);

    expect(find.text('All clear'), findsOneWidget);
    expect(find.byType(HudPreview), findsWidgets);
    await tester.pump(const Duration(seconds: 3)); // K appears
    await tester.pump(const Duration(milliseconds: 100));
    expect(find.textContaining('K band'), findsWidgets);
    await tester.pump(const Duration(seconds: 4)); // detector auto-mutes
    await tester.pump(const Duration(milliseconds: 100));
    expect(find.text('All clear'), findsOneWidget);

    await scrollTo(
        tester, find.text('Silent'), scrollableIn(DashboardPage));
    await tester.tap(find.text('Silent').hitTestable());
    await tester.pump(const Duration(milliseconds: 100));
    expect(fake.state.mode, 'silent');
    await tester.tap(find.text('Normal').hitTestable());
    await tester.pump(const Duration(milliseconds: 100));
    expect(fake.state.mode, 'normal');

    await tearDownApp(tester, session);
  });

  testWidgets('settings toggle writes through and unpair re-enrolls live',
      (tester) async {
    final (fake, session) = await pairSimulator(tester);

    await tester.tap(find.text('Settings'));
    await settle(tester);
    await scrollTo(tester, find.text('Ka blip'), scrollableIn(SettingsPage));
    await tester.tap(find.text('Ka blip').hitTestable());
    await tester.pump(const Duration(milliseconds: 200));
    expect(fake.state.blipKa, false);

    await scrollTo(
        tester, find.text('Radar detector'), scrollableIn(SettingsPage));
    await tester.tap(find.text('Radar detector').hitTestable());
    await settle(tester);
    expect(find.textContaining('Uniden R8'), findsWidgets);
    await tester.tap(find.text('Unpair detector…'));
    await settle(tester);
    await tester.tap(find.text('Yes, unpair it'));
    await tester.pump(const Duration(milliseconds: 300));
    expect(fake.state.detectorEnrolled, false);
    await tester.pump(const Duration(seconds: 5)); // scripted re-enroll
    expect(fake.state.detectorEnrolled, true);
    // The detector page refetches info? on the link change; let that
    // round-trip land so no request timer outlives the tree.
    await tester.pump(const Duration(milliseconds: 300));

    await tearDownApp(tester, session);
  });

  testWidgets('idle animation writes through to the panel', (tester) async {
    final (fake, session) = await pairSimulator(tester);

    await tester.tap(find.text('Settings'));
    await settle(tester);
    await scrollTo(
        tester, find.text('Idle animation'), scrollableIn(SettingsPage));
    await tester.tap(find.text('Sweep').hitTestable());
    await tester.pump(const Duration(milliseconds: 200));
    expect(fake.state.radarStyle, RadarStyle.arcs);

    await tester.tap(find.text('Flow').hitTestable());
    await tester.pump(const Duration(milliseconds: 200));
    expect(fake.state.radarStyle, RadarStyle.flow);

    await tearDownApp(tester, session);
  });
}
