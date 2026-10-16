import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';

/// Colours of the Hyprland rice. On Linux, wallust derives them from the
/// wallpaper and writes `~/.config/openthx/colors.json` (template in the
/// dotfiles repo: wallust/templates/openthx.json):
///
///   {"background": "#140b06", "foreground": "#f3d9c6", "accent": "#ff6a1a", "warn": "#e0303a"}
///
/// Without that file (e.g. on Windows) the built-in Ichigo palette is used.
@immutable
class RicePalette {
  const RicePalette({required this.bg, required this.fg, required this.accent, required this.warn});

  static const ichigo = RicePalette(
    bg: Color(0xFF140B06),
    fg: Color(0xFFF3D9C6),
    accent: Color(0xFFFF6A1A),
    warn: Color(0xFFE0303A),
  );

  final Color bg;
  final Color fg;
  final Color accent;
  final Color warn;

  /// The window: the background with a touch of the accent.
  Color get win => Color.lerp(bg, accent, 0.07)!;

  /// btop-style boxes, a little darker than the window.
  Color get box => Color.lerp(bg, Colors.black, 0.2)!.withValues(alpha: 0.84);

  /// Box borders and dashed row separators.
  Color get line => accent.withValues(alpha: 0.35);

  /// Unlit segments of meters and bars.
  Color get dim => accent.withValues(alpha: 0.14);

  /// Secondary text.
  Color get muted => Color.lerp(fg, bg, 0.4)!;

  static RicePalette? fromJson(Map<String, dynamic> j) {
    Color? c(String key) {
      final v = j[key];
      if (v is! String) return null;
      final hex = v.replaceFirst('#', '');
      if (hex.length != 6 && hex.length != 8) return null;
      final n = int.tryParse(hex, radix: 16);
      if (n == null) return null;
      return Color(hex.length == 6 ? 0xFF000000 | n : n);
    }

    final bg = c('background'), fg = c('foreground'), accent = c('accent');
    if (bg == null || fg == null || accent == null) return null;
    return RicePalette(bg: bg, fg: fg, accent: accent, warn: c('warn') ?? ichigo.warn);
  }

  @override
  bool operator ==(Object other) =>
      other is RicePalette && other.bg == bg && other.fg == fg && other.accent == accent && other.warn == warn;

  @override
  int get hashCode => Object.hash(bg, fg, accent, warn);
}

/// Holds the current palette and reloads it when wallust rewrites the file.
class RiceTheme extends ChangeNotifier {
  RiceTheme() {
    _check();
    _timer = Timer.periodic(const Duration(seconds: 1), (_) => _check());
  }

  /// OPENTHX_COLORS, else `$XDG_CONFIG_HOME/openthx/colors.json` on Linux and
  /// `%APPDATA%\openthx\colors.json` on Windows.
  static final File? file = (() {
    final env = Platform.environment;
    final override = env['OPENTHX_COLORS'];
    if (override != null) return File(override);
    if (Platform.isWindows) {
      final appData = env['APPDATA'];
      return appData == null ? null : File('$appData\\openthx\\colors.json');
    }
    final config = env['XDG_CONFIG_HOME'] ?? (env['HOME'] == null ? null : '${env['HOME']}/.config');
    return config == null ? null : File('$config/openthx/colors.json');
  })();

  RicePalette palette = RicePalette.ichigo;
  Timer? _timer;
  DateTime? _modified;

  void _check() {
    final f = file;
    if (f == null) return;
    DateTime? modified;
    try {
      modified = f.statSync().type == FileSystemEntityType.notFound ? null : f.lastModifiedSync();
    } on FileSystemException {
      modified = null;
    }
    if (modified == _modified) return;
    _modified = modified;
    var next = RicePalette.ichigo;
    if (modified != null) {
      try {
        // A half-written file keeps the current palette until the next change.
        next = RicePalette.fromJson(jsonDecode(f.readAsStringSync()) as Map<String, dynamic>) ?? palette;
      } on Object {
        next = palette;
      }
    }
    if (next != palette) {
      palette = next;
      notifyListeners();
    }
  }

  @override
  void dispose() {
    _timer?.cancel();
    super.dispose();
  }
}
