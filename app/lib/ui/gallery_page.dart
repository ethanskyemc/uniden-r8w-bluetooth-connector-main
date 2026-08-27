/// The screens gallery: every frame the panel can pull, grouped like the
/// mockup, with "edited" badges on overridden screens. Tap to repaint.
library;

import 'package:flutter/material.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../models/models.dart';
import '../models/screen_defaults.dart';
import '../state/demo.dart';
import '../state/session.dart';
import '../theme.dart';
import 'editor_page.dart';
import 'widgets/led_grid.dart';

class GalleryPage extends ConsumerWidget {
  const GalleryPage({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final session = ref.watch(sessionProvider);
    final panel = session.panel;
    final demo = ref.watch(panelDemoProvider);

    return Scaffold(
      appBar: AppBar(
        title: const Text('Screens'),
        actions: [
          // One-off tour on the real panel: every screen, a couple of
          // seconds each, via the volatile preview (nothing persists).
          IconButton(
            tooltip: demo.running ? 'Stop the demo' : 'Demo on the panel',
            icon: Icon(demo.running
                ? Icons.stop_circle_outlined
                : Icons.play_circle_outline),
            onPressed: panel == null
                ? null
                : () => demo.running ? demo.cancel() : demo.run(),
          ),
        ],
      ),
      body: ListView(
        padding: const EdgeInsets.symmetric(horizontal: 16),
        children: [
          if (demo.running)
            Padding(
              padding: const EdgeInsets.only(bottom: 8),
              child: Card(
                child: ListTile(
                  leading: const SizedBox(
                    width: 22,
                    height: 22,
                    child: CircularProgressIndicator(strokeWidth: 2.5),
                  ),
                  title: Text('Showing on panel: ${demo.currentLabel ?? "…"}'),
                  subtitle: Text('${demo.index + 1} of ${demo.total} — the '
                      'panel returns to live state when the tour ends'),
                  trailing: TextButton(
                      onPressed: demo.cancel, child: const Text('Stop')),
                ),
              ),
            ),
          const Text(
            'Every face and alert your panel can pull. Tap one to repaint it.',
            style: TextStyle(color: R8wColors.muted, fontSize: 13.5),
          ),
          for (final group in ScreenGroup.values) ...[
            Padding(
              padding: const EdgeInsets.only(left: 6, top: 16, bottom: 6),
              child: Text(group.label,
                  style: const TextStyle(
                      color: R8wColors.faint, fontWeight: FontWeight.w800)),
            ),
            GridView.count(
              crossAxisCount: 2,
              shrinkWrap: true,
              physics: const NeverScrollableScrollPhysics(),
              mainAxisSpacing: 12,
              crossAxisSpacing: 12,
              childAspectRatio: 1.35,
              children: [
                for (final id
                    in ScreenId.values.where((s) => s.group == group))
                  _ScreenTile(
                    id: id,
                    art: panel?.screens[id] ??
                        ScreenArt(defaultScreenRows[id]!,
                            const Rgb(255, 255, 255)),
                  ),
              ],
            ),
          ],
          const SizedBox(height: 24),
        ],
      ),
    );
  }
}

class _ScreenTile extends ConsumerWidget {
  final ScreenId id;
  final ScreenArt art;
  const _ScreenTile({required this.id, required this.art});

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    return InkWell(
      borderRadius: BorderRadius.circular(16),
      onTap: () => Navigator.of(context).push(
        MaterialPageRoute(builder: (_) => EditorPage(id: id, initial: art)),
      ),
      child: Container(
        decoration: BoxDecoration(
          color: R8wColors.surface,
          borderRadius: BorderRadius.circular(16),
        ),
        padding: const EdgeInsets.all(10),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Expanded(
              child: Center(
                child: FittedBox(
                  child: LedGrid(
                    rows: art.rows,
                    color: art.color,
                    strength: id.hasStrength
                        ? (id == ScreenId.alertLaser ? 8 : 5)
                        : null,
                    cellSize: 9,
                  ),
                ),
              ),
            ),
            const SizedBox(height: 6),
            Row(
              children: [
                Expanded(
                  child: Text(id.label,
                      style: const TextStyle(
                          fontWeight: FontWeight.w700, fontSize: 13.5)),
                ),
                if (art.overridden)
                  Container(
                    padding: const EdgeInsets.symmetric(
                        horizontal: 8, vertical: 2),
                    decoration: BoxDecoration(
                      color: R8wColors.accent,
                      borderRadius: BorderRadius.circular(999),
                    ),
                    child: const Text('edited',
                        style: TextStyle(
                            fontSize: 10,
                            fontWeight: FontWeight.w800,
                            color: R8wColors.accentInk)),
                  ),
              ],
            ),
          ],
        ),
      ),
    );
  }
}
