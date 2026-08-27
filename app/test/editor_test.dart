import 'package:flutter/material.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/models/models.dart';
import 'package:r8w_panel/models/screen_defaults.dart';
import 'package:r8w_panel/ui/editor_page.dart';
import 'package:r8w_panel/ui/widgets/led_grid.dart';

Future<void> pumpEditor(WidgetTester tester, {ScreenId? id}) async {
  final screen = id ?? ScreenId.faceConnected;
  await tester.pumpWidget(ProviderScope(
    child: MaterialApp(
      home: EditorPage(
        id: screen,
        initial: ScreenArt(
            defaultScreenRows[screen]!, const Rgb(255, 255, 255)),
      ),
    ),
  ));
}

Finder editingGrid() => find.byWidgetPredicate(
    (widget) => widget is LedGrid && widget.editing);

void main() {
  testWidgets('drag paints cells and enables save', (tester) async {
    await pumpEditor(tester);
    final origin = tester.getTopLeft(editingGrid());

    // Row 2 of the connected face is empty. Inside a scrollable the pan
    // only wins the arena after ~36 px, so stroke well past the slop; the
    // down cell is recovered via DragStartBehavior.down, and cells crossed
    // before acceptance are (by design) skipped.
    final gesture = await tester
        .startGesture(origin + const Offset(8 + 14, 8 + 2 * 30 + 14));
    await gesture.moveBy(const Offset(40, 0));
    await gesture.moveBy(const Offset(30, 0));
    await gesture.moveBy(const Offset(30, 0));
    await gesture.up();
    await tester.pump();

    final grid = tester.widget<LedGrid>(editingGrid());
    expect(grid.rows[2][0], '#', reason: 'down cell painted');
    expect(grid.rows[2][2], '#', reason: 'crossed cell painted');
    expect(grid.rows[2][3], '#', reason: 'final cell painted');

    final save = tester.widget<FilledButton>(
        find.widgetWithText(FilledButton, 'Save to panel'));
    expect(save.onPressed, isNotNull);
  });

  testWidgets('lit tool tap-toggles, strength tool stamps digits',
      (tester) async {
    await pumpEditor(tester, id: ScreenId.alertK);
    final origin = tester.getTopLeft(editingGrid());
    // Default alert_k row 0 is '.#..#.....': cell (0,1) is lit.
    final litCell = origin + const Offset(8 + 30 + 14, 8 + 14);
    final gesture = await tester.startGesture(litCell);
    await gesture.up();
    await tester.pump();
    var grid = tester.widget<LedGrid>(editingGrid());
    expect(grid.rows[0][1], '.', reason: 'tap on lit cell toggles it off');

    // Switch to the strength tool and stamp a digit.
    await tester.tap(find.text('Strength 5'));
    await tester.pump();
    final gesture2 = await tester.startGesture(litCell);
    await gesture2.up();
    await tester.pump();
    grid = tester.widget<LedGrid>(editingGrid());
    expect(grid.rows[0][1], '5');
  });

  testWidgets('strength tool is disabled on face screens', (tester) async {
    await pumpEditor(tester, id: ScreenId.faceConnected);
    expect(
        find.text('Strength cells only light on alert and direction '
            'screens.'),
        findsOneWidget);
  });

  testWidgets('undo restores the previous frame', (tester) async {
    await pumpEditor(tester);
    final origin = tester.getTopLeft(editingGrid());
    final before =
        tester.widget<LedGrid>(editingGrid()).rows.join('/');
    final gesture =
        await tester.startGesture(origin + const Offset(8 + 14, 8 + 14));
    await gesture.moveBy(const Offset(40, 0)); // past the pan slop
    await gesture.up();
    await tester.pump();
    expect(tester.widget<LedGrid>(editingGrid()).rows.join('/'),
        isNot(before));
    await tester.tap(find.byIcon(Icons.undo));
    await tester.pump();
    expect(tester.widget<LedGrid>(editingGrid()).rows.join('/'), before);
  });
}
