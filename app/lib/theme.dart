/// The visual system from DESIGN.md: dark warm plum-charcoal, one warm
/// amber accent, generous radii. LED art colors never come from here —
/// they come from the device, through boost().
library;

import 'package:flutter/material.dart';

abstract final class R8wColors {
  static const bg = Color(0xFF211B26);
  static const surface = Color(0xFF2C2533);
  static const surface2 = Color(0xFF3A3143);
  static const line = Color(0xFF463C50);
  static const ink = Color(0xFFF4EFF7);
  static const muted = Color(0xFFB4A9BE);
  static const faint = Color(0xFF8D8198);
  static const accent = Color(0xFFF0A03C);
  static const accentInk = Color(0xFF3A2508);
  static const well = Color(0xFF17131B);
  static const danger = Color(0xFFE0606E);

  static const scanning = Color(0xFF56A8FF);
  static const connecting = Color(0xFFFFB04D);
  static const connected = Color(0xFF5FDD85);
  static const backoff = Color(0xFFFF6B7A);
  static const pairing = Color(0xFFE879F9);
}

/// Ports boost() from web/serial-panel.html: firmware hues are dim
/// (face_level ~12); previews brighten them for LCD visibility without
/// shifting the hue.
Color boost(int r, int g, int b) {
  final m = [r, g, b].reduce((a, c) => a > c ? a : c);
  if (m == 0) return R8wColors.well;
  final f = (210 / m).clamp(0.0, 18.0);
  return Color.fromARGB(
    255,
    (r * f).round().clamp(0, 255),
    (g * f).round().clamp(0, 255),
    (b * f).round().clamp(0, 255),
  );
}

ThemeData buildTheme() {
  const scheme = ColorScheme.dark(
    surface: R8wColors.bg,
    surfaceContainer: R8wColors.surface,
    surfaceContainerHigh: R8wColors.surface2,
    primary: R8wColors.accent,
    onPrimary: R8wColors.accentInk,
    secondary: R8wColors.pairing,
    error: R8wColors.danger,
    onSurface: R8wColors.ink,
    onSurfaceVariant: R8wColors.muted,
    outline: R8wColors.line,
  );
  final base = ThemeData(useMaterial3: true, colorScheme: scheme);
  return base.copyWith(
    scaffoldBackgroundColor: R8wColors.bg,
    cardTheme: const CardThemeData(
      color: R8wColors.surface,
      elevation: 0,
      margin: EdgeInsets.symmetric(vertical: 6),
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.all(Radius.circular(20)),
      ),
    ),
    appBarTheme: const AppBarTheme(
      backgroundColor: R8wColors.bg,
      elevation: 0,
      titleTextStyle: TextStyle(
        color: R8wColors.ink,
        fontSize: 22,
        fontWeight: FontWeight.w800,
      ),
    ),
    filledButtonTheme: FilledButtonThemeData(
      style: FilledButton.styleFrom(
        minimumSize: const Size.fromHeight(52),
        shape: RoundedRectangleBorder(
          borderRadius: BorderRadius.circular(16),
        ),
        textStyle: const TextStyle(fontSize: 16, fontWeight: FontWeight.w800),
      ),
    ),
    switchTheme: SwitchThemeData(
      thumbColor: WidgetStateProperty.resolveWith((states) =>
          states.contains(WidgetState.selected)
              ? R8wColors.accentInk
              : R8wColors.muted),
      trackColor: WidgetStateProperty.resolveWith((states) =>
          states.contains(WidgetState.selected)
              ? R8wColors.accent
              : R8wColors.surface2),
    ),
    sliderTheme: const SliderThemeData(
      activeTrackColor: R8wColors.accent,
      thumbColor: R8wColors.accent,
      inactiveTrackColor: R8wColors.surface2,
    ),
    dividerTheme: const DividerThemeData(color: R8wColors.line, space: 1),
    snackBarTheme: SnackBarThemeData(
      backgroundColor: R8wColors.surface2,
      contentTextStyle: const TextStyle(
          color: R8wColors.ink, fontWeight: FontWeight.w700),
      behavior: SnackBarBehavior.floating,
      shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(14)),
    ),
  );
}
