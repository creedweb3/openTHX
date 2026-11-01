import 'dart:async';
import 'dart:io';
import 'dart:math' as math;

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'engine.dart';
import 'eq_profiles.dart';
import 'rice.dart';
import 'settings.dart';
import 'setup_check.dart';

/// `openthx.exe --check-setup` (the installer's last step): open on the
/// settings tab and run the setup check at once. Cleared after the first run.
bool checkSetupAtStart = false;

Future<void> main(List<String> args) async {
  WidgetsFlutterBinding.ensureInitialized();
  checkSetupAtStart = args.contains('--check-setup');
  // Windows 11 draws acrylic behind the window (runner); the app then paints
  // its background translucent, so the desktop shows through blurred.
  runApp(OpenThxApp(translucent: Platform.isWindows && await _hasBackdrop()));
}

/// Asks the runner whether acrylic is on. Dart can start before the runner
/// has registered its channel, so retry briefly before giving up.
Future<bool> _hasBackdrop() async {
  for (var i = 0; i < 40; i++) {
    try {
      return await _windowChannel.invokeMethod<bool>('backdrop') ?? false;
    } on MissingPluginException {
      await Future<void>.delayed(const Duration(milliseconds: 25));
    }
  }
  return false;
}

// ---- Hyprland rice look: wallust colours, square boxes, mono, lowercase ---------------

const _fontFamily = 'JetBrainsMono Nerd Font';
const _fontFallback = ['JetBrainsMono NF', 'JetBrains Mono', 'Cascadia Mono', 'Consolas', 'monospace'];

/// The current [RicePalette], rebuilt when wallust writes new colours.
class Rice extends InheritedNotifier<RiceTheme> {
  const Rice({super.key, required RiceTheme theme, required super.child}) : super(notifier: theme);

  static RicePalette of(BuildContext context) =>
      context.dependOnInheritedWidgetOfExactType<Rice>()?.notifier?.palette ?? RicePalette.ichigo;
}

class OpenThxApp extends StatefulWidget {
  const OpenThxApp({super.key, this.translucent = false});

  /// The window has a blurred backdrop: paint the background at 0.88 alpha.
  final bool translucent;

  @override
  State<OpenThxApp> createState() => _OpenThxAppState();
}

class _OpenThxAppState extends State<OpenThxApp> {
  final rice = RiceTheme();

  @override
  void dispose() {
    rice.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return Rice(
      theme: rice,
      child: ListenableBuilder(
        listenable: rice,
        builder: (context, _) {
          final p = rice.palette;
          return MaterialApp(
            title: 'openthx',
            debugShowCheckedModeBanner: false,
            theme: ThemeData(
              brightness: Brightness.dark,
              fontFamily: _fontFamily,
              fontFamilyFallback: _fontFallback,
              scaffoldBackgroundColor: widget.translucent ? p.win.withValues(alpha: 0.88) : p.win,
              colorScheme: ColorScheme.dark(primary: p.accent, onPrimary: p.bg, surface: p.win, onSurface: p.fg, error: p.warn),
              textTheme: TextTheme(bodyMedium: TextStyle(color: p.fg, fontSize: 13)),
              textSelectionTheme: TextSelectionThemeData(cursorColor: p.accent, selectionColor: p.line),
              scrollbarTheme: ScrollbarThemeData(thumbColor: WidgetStatePropertyAll(p.line), radius: Radius.zero),
            ),
            home: const Shell(),
          );
        },
      ),
    );
  }
}

/// btop-style box with its title in the border: `[ apps ]`.
class RiceBox extends StatelessWidget {
  const RiceBox({super.key, required this.title, required this.child});

  final String title;
  final Widget child;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    return Stack(clipBehavior: Clip.none, children: [
      Container(
        width: double.infinity,
        margin: const EdgeInsets.only(top: 8),
        padding: const EdgeInsets.fromLTRB(12, 18, 12, 12),
        decoration: BoxDecoration(color: p.box, border: Border.all(color: p.line)),
        child: child,
      ),
      Positioned(
        left: 10,
        top: 0,
        child: Container(
          color: p.bg,
          padding: const EdgeInsets.symmetric(horizontal: 6),
          child: Text('[ $title ]', style: TextStyle(fontSize: 11, height: 1.45, color: p.accent)),
        ),
      ),
    ]);
  }
}

/// Square button. Selected (or [filled]) ones take the accent as background,
/// like the active workspace in Waybar; [quiet] ones have the box border.
class RiceButton extends StatelessWidget {
  const RiceButton({
    super.key,
    required this.label,
    required this.onPressed,
    this.selected = false,
    this.quiet = false,
    this.size,
    this.semanticLabel,
    this.warn = false,
  });

  final String label;
  final VoidCallback? onPressed;
  final bool selected;
  final bool quiet;
  final bool warn;
  final Size? size;
  final String? semanticLabel;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final enabled = onPressed != null;
    final edge = warn ? p.warn : p.accent;
    final Color border, text;
    Color? fill;
    if (!enabled) {
      border = p.line;
      text = p.muted;
    } else if (selected) {
      border = edge;
      fill = edge;
      text = p.bg;
    } else {
      border = quiet ? p.line : edge;
      text = quiet ? p.fg : edge;
    }
    return Semantics(
      button: true,
      selected: selected,
      enabled: enabled,
      label: semanticLabel,
      child: MouseRegion(
        cursor: enabled ? SystemMouseCursors.click : SystemMouseCursors.basic,
        child: GestureDetector(
          onTap: onPressed,
          child: Container(
            width: size?.width,
            height: size?.height,
            constraints: const BoxConstraints(minHeight: 30, minWidth: 30),
            padding: size == null ? const EdgeInsets.symmetric(horizontal: 10) : EdgeInsets.zero,
            decoration: BoxDecoration(color: fill ?? (quiet ? p.box : null), border: Border.all(color: border)),
            // Center with factors keeps the button as wide as its label inside a Wrap.
            child: Center(
              widthFactor: 1,
              heightFactor: 1,
              child: Text(label,
                  textAlign: TextAlign.center,
                  style: TextStyle(fontSize: 12, color: text, fontWeight: selected ? FontWeight.w700 : FontWeight.w400)),
            ),
          ),
        ),
      ),
    );
  }
}

/// One `label ... value` line with a dashed rule under it.
class DashedRow extends StatelessWidget {
  const DashedRow({super.key, required this.children, this.last = false});

  final List<Widget> children;
  final bool last;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    return CustomPaint(
      painter: last ? null : _DashedRule(p.line),
      child: Padding(padding: const EdgeInsets.symmetric(vertical: 6), child: Row(children: children)),
    );
  }
}

class _DashedRule extends CustomPainter {
  _DashedRule(this.color);

  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final paint = Paint()..color = color;
    for (var x = 0.0; x < size.width; x += 6) {
      canvas.drawLine(Offset(x, size.height - 0.5), Offset(math.min(x + 3, size.width), size.height - 0.5), paint);
    }
  }

  @override
  bool shouldRepaint(_DashedRule old) => old.color != color;
}

/// Muted small text.
class Note extends StatelessWidget {
  const Note(this.text, {super.key, this.color});

  final String text;
  final Color? color;

  @override
  Widget build(BuildContext context) => Text(text, style: TextStyle(fontSize: 12, color: color ?? Rice.of(context).muted));
}

InputDecoration _fieldDecoration(RicePalette p, {String? hint}) => InputDecoration(
      hintText: hint,
      hintStyle: TextStyle(color: p.muted),
      isDense: true,
      filled: true,
      fillColor: p.box,
      counterStyle: TextStyle(color: p.muted, fontSize: 11),
      contentPadding: const EdgeInsets.symmetric(horizontal: 10, vertical: 12),
      border: OutlineInputBorder(borderRadius: BorderRadius.zero, borderSide: BorderSide(color: p.line)),
      enabledBorder: OutlineInputBorder(borderRadius: BorderRadius.zero, borderSide: BorderSide(color: p.line)),
      focusedBorder: OutlineInputBorder(borderRadius: BorderRadius.zero, borderSide: BorderSide(color: p.accent)),
    );

// ---- Settings editor state shared by the EQ and calibration tabs ----------------------

class SettingsEditor extends ChangeNotifier {
  SettingsEditor(this.engine) : profiles = _profileFile == null ? EqProfileStore.defaults() : EqProfileStore.load(_profileFile!) {
    engine.addListener(_onEngine);
  }

  /// `<root>/profiles/eq_profiles.json`, next to the engine's own files.
  static final File? _profileFile = (() {
    final root = EngineClient.findRoot();
    final sep = Platform.pathSeparator;
    return root == null ? null : File('$root${sep}profiles${sep}eq_profiles.json');
  })();

  final EngineClient engine;
  final EqProfileStore profiles;
  ThxSettings? settings;
  int _loadedVersion = -1;
  bool _loading = false;
  Timer? _debounce;
  Timer? _saveTimer;

  void _onEngine() {
    if (engine.connection == EngineConnection.connected && engine.settingsVersion != _loadedVersion && !_loading) load();
  }

  Future<void> load() async {
    _loading = true;
    try {
      final (stream, device, comm) = await engine.fetchSettings();
      settings = ThxSettings(stream, device, comm);
      _loadedVersion = engine.settingsVersion;
      notifyListeners();
    } on TimeoutException {
      // retried on the next status update
    } finally {
      _loading = false;
    }
  }

  /// Apply an edit locally at once and send it to the engine shortly after,
  /// so dragging a slider does not flood THX with updates.
  void edit(void Function(ThxSettings s) change) {
    final s = settings;
    if (s == null) return;
    change(s);
    notifyListeners();
    _debounce?.cancel();
    _debounce = Timer(const Duration(milliseconds: 120), () => engine.sendSettings(s.streamBytes(), s.deviceBytes(), s.commBytes()));
  }

  // ---- Global EQ profiles (Razer's eqProfile list, saved by the app) ----

  /// Selecting, adding or deleting a profile applies its bands and all three
  /// effects, as Razer does whenever the selected profile changes.
  void _applyProfile() {
    _profilesChanged();
    edit(profiles.current.applyTo);
  }

  void selectProfile(int index) {
    profiles.select(index);
    _applyProfile();
  }

  void addProfile() {
    profiles.add();
    _applyProfile();
  }

  void deleteProfile() {
    if (profiles.delete()) _applyProfile();
  }

  void renameProfile(String name) {
    if (profiles.rename(name)) _profilesChanged();
  }

  void moveProfile(int delta) {
    if (profiles.move(delta)) _profilesChanged();
  }

  /// One band dragged to a whole dB value. On a built-in profile this forks
  /// a "Custom N" profile, which is then applied (default effects included).
  void setBand(int band, int db) {
    final s = settings;
    if (s == null) return;
    final bands = [for (final g in s.eq) g.round()]..[band] = db;
    if (profiles.setBands(bands)) {
      _applyProfile();
    } else {
      _profilesChanged();
      edit((x) => x.setEq([for (final b in profiles.current.bands) b.toDouble()]));
    }
  }

  /// A knob or switch change, kept in the selected profile (built-in too).
  void setEffect(Effect e, {bool? on, int? value}) {
    final s = settings;
    if (s == null) return;
    final v = EffectValue(value ?? (s.effectLevel(e) * 100).round(), on ?? s.effectOn(e));
    profiles.setEffect(e, v);
    _profilesChanged();
    edit((x) => x.setEffect(e, on: v.on, level: profiles.current.effects[e]!.value / 100));
  }

  void _profilesChanged() {
    notifyListeners();
    _saveTimer?.cancel();
    _saveTimer = Timer(const Duration(milliseconds: 300), _saveProfiles);
  }

  void _saveProfiles() {
    try {
      final f = _profileFile;
      if (f != null) profiles.save(f);
    } on FileSystemException catch (e) {
      debugPrint('Could not save EQ profiles: $e');
    }
  }

  @override
  void dispose() {
    engine.removeListener(_onEngine);
    _debounce?.cancel();
    if (_saveTimer?.isActive ?? false) {
      _saveTimer!.cancel();
      _saveProfiles();
    }
    super.dispose();
  }
}

/// Recent headphone peaks, one per status push (every 200 ms), for the
/// cava-style meter.
class LevelHistory {
  static const length = 48;

  final List<double> db = List.filled(length, -60, growable: true);

  void add(double peak) {
    db
      ..removeAt(0)
      ..add(20 * math.log(math.max(peak, 1e-5)) / math.ln10);
  }
}

/// Clickable horizontal segments, as btop draws meters. [lit] decides each
/// segment's fill; [pick] gets the segment index.
class SegBar extends StatelessWidget {
  const SegBar({super.key, required this.count, required this.lit, required this.pick, this.mark, this.semantic, this.height = 22});

  final int count;
  final bool Function(int i) lit;
  final ValueChanged<int> pick;

  /// A segment drawn in the foreground colour (the current value).
  final int? mark;
  final String Function(int i)? semantic;
  final double height;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    return LayoutBuilder(builder: (context, box) {
      int at(double x) => (x / box.maxWidth * count).floor().clamp(0, count - 1);
      return MouseRegion(
        cursor: SystemMouseCursors.click,
        child: GestureDetector(
          onTapDown: (d) => pick(at(d.localPosition.dx)),
          onHorizontalDragUpdate: (d) => pick(at(d.localPosition.dx)),
          child: SizedBox(
            height: height,
            child: Row(children: [
              for (var i = 0; i < count; i++)
                Expanded(
                  child: Semantics(
                    label: semantic?.call(i),
                    button: true,
                    child: Container(
                      margin: EdgeInsets.only(right: i == count - 1 ? 0 : (count > 40 ? 1 : 2)),
                      color: i == mark ? p.fg : (lit(i) ? p.accent : p.dim),
                    ),
                  ),
                ),
            ]),
          ),
        ),
      );
    });
  }
}

/// A volume bar (0..1) and its percentage. While it is dragged, and briefly
/// after, it shows where it was put rather than the engine's last report, so
/// it does not jump back before the system has the new value.
class VolumeBar extends StatefulWidget {
  const VolumeBar({super.key, required this.value, required this.onChanged, required this.semantic, this.count = 51, this.height = 22});

  final double value;
  final ValueChanged<double> onChanged;
  final String semantic;
  final int count;
  final double height;

  @override
  State<VolumeBar> createState() => _VolumeBarState();
}

class _VolumeBarState extends State<VolumeBar> {
  double? _local;
  DateTime _at = DateTime(0);

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final held = _local != null && DateTime.now().difference(_at) < const Duration(milliseconds: 800);
    final v = (held ? _local! : widget.value).clamp(0.0, 1.0);
    final steps = widget.count - 1;
    final at = (v * steps).round();
    return Row(children: [
      Expanded(
        child: SegBar(
          count: widget.count,
          height: widget.height,
          lit: (i) => i <= at,
          mark: at,
          semantic: (i) => '${widget.semantic} ${(i / steps * 100).round()}%',
          pick: (i) {
            if (i == at && held) return;
            setState(() {
              _local = i / steps;
              _at = DateTime.now();
            });
            widget.onChanged(i / steps);
          },
        ),
      ),
      SizedBox(width: 46, child: Text('${(v * 100).round()}%', textAlign: TextAlign.right, style: TextStyle(color: p.accent))),
    ]);
  }
}

/// Continuous bar for a 10..100 effect level with a tick every 10. Click or
/// drag anywhere to set the exact value.
class LevelBar extends StatelessWidget {
  const LevelBar({super.key, required this.value, required this.on, required this.onChanged, required this.semantic});

  final int value;
  final bool on;
  final ValueChanged<int> onChanged;
  final String semantic;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    const lo = EffectValue.min, hi = EffectValue.max;
    return LayoutBuilder(builder: (context, box) {
      void set(double x) => onChanged((lo + x / box.maxWidth * (hi - lo)).round().clamp(lo, hi));
      return Semantics(
        label: semantic,
        value: '$value',
        slider: true,
        child: MouseRegion(
          cursor: SystemMouseCursors.click,
          child: GestureDetector(
            onTapDown: (d) => set(d.localPosition.dx),
            onHorizontalDragUpdate: (d) => set(d.localPosition.dx),
            child: SizedBox(
              height: 24,
              child: CustomPaint(painter: _LevelPainter((value - lo) / (hi - lo), on ? p.accent : p.muted, p.dim, p.bg)),
            ),
          ),
        ),
      );
    });
  }
}

class _LevelPainter extends CustomPainter {
  _LevelPainter(this.fill, this.color, this.track, this.tick);

  final double fill;
  final Color color, track, tick;

  @override
  void paint(Canvas canvas, Size size) {
    canvas.drawRect(Offset.zero & size, Paint()..color = track);
    canvas.drawRect(Rect.fromLTWH(0, 0, size.width * fill, size.height), Paint()..color = color);
    for (var i = 1; i < 9; i++) {
      final x = size.width * i / 9;
      canvas.drawRect(Rect.fromLTWH(x - 1, 0, 2, size.height), Paint()..color = tick);
    }
  }

  @override
  bool shouldRepaint(_LevelPainter old) => old.fill != fill || old.color != color || old.track != track || old.tick != tick;
}

/// Small square button (↑ ↓ + − ‹ ›).
class SquareButton extends StatelessWidget {
  const SquareButton(this.label, {super.key, required this.onPressed, required this.semanticLabel});

  final String label;
  final VoidCallback? onPressed;
  final String semanticLabel;

  @override
  Widget build(BuildContext context) =>
      RiceButton(label: label, onPressed: onPressed, size: const Size(30, 28), semanticLabel: semanticLabel);
}

/// `label ........ control` line.
Widget _row(BuildContext context, String label, Widget control, {bool last = false}) =>
    DashedRow(last: last, children: [Expanded(child: Text(label)), control]);

// ---- Shell ---------------------------------------------------------------------------

enum Section { audio, apps, eq, calibration, games, settings }

class Shell extends StatefulWidget {
  const Shell({super.key});

  @override
  State<Shell> createState() => _ShellState();
}

class _ShellState extends State<Shell> {
  final engine = EngineClient();
  late final editor = SettingsEditor(engine);
  final levels = LevelHistory();
  EngineStatus? _lastStatus;
  Section section = checkSetupAtStart ? Section.settings : Section.audio;

  @override
  void initState() {
    super.initState();
    engine.addListener(_onEngine);
    engine.start();
    // The tray menu's "quit" (Windows runner) or the menu bar item's (macOS runner).
    if (Platform.isWindows || Platform.isMacOS) {
      _windowChannel.setMethodCallHandler((call) async {
        if (call.method == 'quit') await quitOpenThx(engine);
      });
    }
  }

  void _onEngine() {
    if (identical(engine.status, _lastStatus)) return;
    _lastStatus = engine.status;
    levels.add(engine.status.hpPeak);
  }

  @override
  void dispose() {
    engine.removeListener(_onEngine);
    editor.dispose();
    engine.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    return Scaffold(
      body: Container(
        // Hyprland draws the 2px accent border on Linux; draw it here elsewhere.
        decoration: Platform.isLinux ? null : BoxDecoration(border: Border.all(color: p.accent, width: 2)),
        child: ListenableBuilder(
          listenable: Listenable.merge([engine, editor]),
          builder: (context, _) => Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
            TopBar(engine: engine, selected: section, onSelect: (s) => setState(() => section = s)),
            Expanded(
              child: SingleChildScrollView(
                padding: const EdgeInsets.fromLTRB(12, 6, 12, 14),
                child: switch (section) {
                  Section.audio => AudioPage(engine: engine, levels: levels),
                  Section.apps => AppsPage(engine: engine),
                  Section.eq => EqPage(editor: editor),
                  Section.calibration => CalibrationPage(editor: editor),
                  Section.games => GamesPage(engine: engine),
                  Section.settings => SettingsPage(engine: engine),
                },
              ),
            ),
          ]),
        ),
      ),
    );
  }
}

/// Short device name for the header: "Headphones (Px7 S3)" -> "px7 s3".
String _deviceShort(String name) {
  final m = RegExp(r'\(([^)]+)\)\s*$').firstMatch(name);
  return (m?.group(1) ?? name).toLowerCase();
}

class TopBar extends StatelessWidget {
  const TopBar({super.key, required this.engine, required this.selected, required this.onSelect});

  final EngineClient engine;
  final Section selected;
  final ValueChanged<Section> onSelect;

  static const labels = {
    Section.audio: 'audio',
    Section.apps: 'apps',
    Section.eq: 'eq',
    Section.calibration: 'calibration',
    Section.games: 'games',
    Section.settings: 'settings',
  };

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final st = engine.status;
    final connected = engine.connection == EngineConnection.connected;
    final on = st.mode != 'bypass';
    Widget box(String text, {Color? color}) => Container(
          constraints: const BoxConstraints(minHeight: 30),
          padding: const EdgeInsets.symmetric(horizontal: 10),
          decoration: BoxDecoration(color: p.box, border: Border.all(color: color ?? p.line)),
          child: Center(
              widthFactor: 1,
              heightFactor: 1,
              child: Text(text, overflow: TextOverflow.ellipsis, style: TextStyle(fontSize: 12, color: color ?? p.fg))),
        );
    final bar = Row(children: [
        Expanded(
          child: Wrap(spacing: 6, runSpacing: 6, children: [
            Container(
              constraints: const BoxConstraints(minHeight: 30),
              padding: const EdgeInsets.symmetric(horizontal: 10),
              color: p.accent,
              child: Center(
                  widthFactor: 1,
                  heightFactor: 1,
                  child: Text('openthx', style: TextStyle(fontSize: 12, fontWeight: FontWeight.w700, color: p.bg))),
            ),
            for (final s in Section.values)
              RiceButton(label: labels[s]!, quiet: true, selected: s == selected, onPressed: () => onSelect(s)),
          ]),
        ),
        const SizedBox(width: 6),
        if (engine.connection == EngineConnection.failed)
          box('engine off', color: p.warn)
        else if (!connected)
          box('starting…')
        else ...[
          // Master switch: Razer's SPATIAL ON / OFF. When the output is not
          // openthx's (real THX, or some other device), it says so and a press
          // brings the output back.
          RiceButton(
            label: switch (st.mode) { 'thx' => 'real thx', 'other' => 'not through openthx', 'bypass' => 'thx off', _ => 'thx on' },
            selected: on,
            warn: st.mode == 'other',
            semanticLabel: 'Spatial audio',
            onPressed: () => engine.setMode(on && st.mode != 'thx' && st.mode != 'other' ? 'bypass' : 'openthx'),
          ),
          if (st.output.isNotEmpty) ...[
            const SizedBox(width: 6),
            // The engine always runs at 48 kHz.
            ConstrainedBox(constraints: const BoxConstraints(maxWidth: 220), child: box('${_deviceShort(st.output)} · 48 khz')),
          ],
        ],
        if (Platform.isWindows) ...[
          const SizedBox(width: 12),
          RiceButton(label: '–', quiet: true, size: const Size(30, 30), semanticLabel: 'Minimise', onPressed: () => _window('minimize')),
          const SizedBox(width: 6),
          // Hides the window; the engine keeps playing. Starting openTHX shows it again.
          RiceButton(label: '×', quiet: true, size: const Size(30, 30), semanticLabel: 'Close window', onPressed: () => _window('hide')),
        ],
      ]);
    return Container(
      padding: const EdgeInsets.all(8),
      decoration: BoxDecoration(border: Border(bottom: BorderSide(color: p.line))),
      // On Windows this header is the title bar (the runner drops the native
      // one): its empty space drags the window, a double-click maximises.
      child: !Platform.isWindows
          ? bar
          : Stack(children: [
              Positioned.fill(
                child: GestureDetector(
                  behavior: HitTestBehavior.opaque,
                  onPanStart: (_) => _window('startDrag'),
                  onDoubleTap: () => _window('toggleMaximize'),
                ),
              ),
              bar,
            ]),
    );
  }
}

/// Window controls implemented by the Windows runner (flutter_window.cpp).
const _windowChannel = MethodChannel('openthx/window');

void _window(String method) => _windowChannel.invokeMethod<void>(method);

/// Stop the engine and close the app: audio is no longer processed.
Future<void> quitOpenThx(EngineClient engine) async {
  await engine.quitEngine();
  if (Platform.isWindows || Platform.isMacOS) {
    await _windowChannel.invokeMethod<void>('exit'); // also removes the tray / menu bar icon
  } else {
    exit(0);
  }
}

/// Two columns that stack on narrow windows.
class Columns extends StatelessWidget {
  const Columns({super.key, required this.left, required this.right, this.leftWidth, this.leftFlex = 1, this.rightFlex = 1});

  final Widget left;
  final Widget right;

  /// Fixed width of the left column, instead of [leftFlex].
  final double? leftWidth;
  final int leftFlex;
  final int rightFlex;

  @override
  Widget build(BuildContext context) {
    return LayoutBuilder(builder: (context, box) {
      if (box.maxWidth < 820) return Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [left, const SizedBox(height: 6), right]);
      return Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
        if (leftWidth != null) SizedBox(width: leftWidth, child: left) else Expanded(flex: leftFlex, child: left),
        const SizedBox(width: 14),
        Expanded(flex: rightFlex, child: right),
      ]);
    });
  }
}

Widget _stack(List<Widget> children) =>
    Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [for (final c in children) Padding(padding: const EdgeInsets.only(top: 6), child: c)]);

// ---- Audio ---------------------------------------------------------------------------

class AudioPage extends StatefulWidget {
  const AudioPage({super.key, required this.engine, required this.levels});

  final EngineClient engine;
  final LevelHistory levels;

  @override
  State<AudioPage> createState() => _AudioPageState();
}

class _AudioPageState extends State<AudioPage> {
  bool devicesOpen = false;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final engine = widget.engine;
    final st = engine.status;
    if (engine.connection == EngineConnection.failed) return SetupBox(engine: engine);
    final on = st.mode != 'bypass';

    final thx = RiceBox(
      title: 'thx spatial audio',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        _row(
            context,
            'spatial processing',
            RiceButton(
                label: on ? 'on' : 'off', selected: on, semanticLabel: 'Spatial audio', onPressed: () => engine.setMode(on ? 'bypass' : 'openthx'))),
        _row(
          context,
          'output device',
          ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 260),
            child: RiceButton(
              label: '${st.output.isEmpty ? 'pick headphones' : st.output.toLowerCase()} ▾',
              semanticLabel: 'Output device',
              onPressed: () => setState(() => devicesOpen = !devicesOpen),
            ),
          ),
          last: !devicesOpen,
        ),
        if (devicesOpen) _DevicePanel(engine: engine, onPicked: () => setState(() => devicesOpen = false)),
        if (Platform.isWindows && st.cableChannels > 0 && st.cableChannels < 8) ...[
          const SizedBox(height: 8),
          Note('the cable is set to ${st.cableChannels} channels, so games send openthx stereo instead of 7.1.', color: p.warn),
          const SizedBox(height: 6),
          Align(alignment: Alignment.centerLeft, child: RiceButton(label: 'set up 7.1', onPressed: () => engine.setUpCable71())),
        ],
      ]),
    );

    // The system's own sliders: moved here or there, both follow.
    Widget volumeRow(String label, double value, String target, {bool last = false}) => Padding(
          padding: EdgeInsets.only(bottom: last ? 0 : 8),
          child: Row(children: [
            SizedBox(width: 150, child: Text(label, overflow: TextOverflow.ellipsis)),
            Expanded(child: VolumeBar(value: value, semantic: '$label volume', onChanged: (v) => engine.setVolume(target, v))),
          ]),
        );
    final volume = RiceBox(
      title: 'volume',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        volumeRow(st.output.isEmpty ? 'headphones' : _deviceShort(st.output), st.hpVolume, 'device'),
        volumeRow('openthx', st.outVolume, 'openthx', last: true),
      ]),
    );

    final sounds = [
      ('openthx', 'openthx', 'apps play through openthx', true),
      // Comparing needs the real THX Spatial device, which only exists on Windows.
      if (Platform.isWindows) ('thx', 'real thx', st.thxAvailable ? 'compare with razer thx' : 'razer thx not found', st.thxAvailable),
      ('bypass', 'bypass', 'no processing at all', true),
    ];
    final listen = RiceBox(
      title: 'listen through',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        for (final (id, name, sub, enabled) in sounds)
          Padding(
              padding: const EdgeInsets.only(bottom: 6),
              child: _ListenRow(name: name, sub: sub, selected: st.mode == id, onPressed: enabled ? () => engine.setMode(id) : null)),
        Note(switch (st.mode) {
          // Linux: the engine's null sink "openTHX" takes the cable's place.
          'bypass' when Platform.isLinux => "default output: openthx. spatial off, as razer's spatial off.",
          'openthx' when Platform.isLinux => 'default output: openthx. apps go through openthx.',
          _ when Platform.isLinux => 'default output is "${st.defaultOutput}", so openthx is not processing. pick one above.',
          // macOS: openTHX taps the apps on the system output itself.
          'bypass' when Platform.isMacOS => "system output: ${st.defaultOutput}. spatial off, as razer's spatial off.",
          'openthx' when Platform.isMacOS => 'system output: ${st.defaultOutput}. apps go through openthx.',
          _ when Platform.isMacOS => 'system output is "${st.defaultOutput}", so openthx is not processing. pick one above.',
          'thx' => 'windows output: speakers (thx spatial). apps go through real thx.',
          'bypass' => "windows output: cable input. spatial off, as razer's spatial off.",
          'openthx' => 'windows output: cable input. apps go through openthx.',
          _ => 'windows output is "${st.defaultOutput}", so neither openthx nor thx is processing. pick one above.',
        }, color: st.mode == 'other' ? p.warn : null),
        const SizedBox(height: 4),
        Note(Platform.isWindows
            ? "switching changes windows' output device, like the sound flyout does."
            : 'switching changes the default output, like the sound settings do.'),
      ]),
    );

    final testing = st.testChannel >= 0;
    final test = RiceBox(
      title: 'test',
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        RiceButton(
          label: testing ? 'stop' : 'test thx spatial',
          selected: true,
          semanticLabel: 'Play a test sound on every virtual speaker',
          onPressed: () => testing ? engine.stopTest() : engine.testSpeakers(),
        ),
        const SizedBox(height: 6),
        const Note('plays the test sound on each virtual speaker in turn, as razer does.'),
      ]),
    );

    final silent = st.hpRmsDb < -90;
    final ears = RiceBox(
      title: 'at your ears',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Row(crossAxisAlignment: CrossAxisAlignment.baseline, textBaseline: TextBaseline.alphabetic, children: [
          Text(silent ? '—' : st.atEarsDb.toStringAsFixed(1), style: TextStyle(fontSize: 40, fontWeight: FontWeight.w700, color: p.accent)),
          const SizedBox(width: 10),
          const Note('db'),
        ]),
        Note('signal ${silent ? '—' : '${st.hpRmsDb.toStringAsFixed(1)} dbfs'} (3 s avg) · '
            '${_deviceShort(st.output)} volume ${(st.hpVolume * 100).round()}% (${st.hpVolumeDb.toStringAsFixed(1)} db)'),
        const SizedBox(height: 10),
        SizedBox(height: 130, child: CustomPaint(painter: CavaBars(widget.levels.db, p.accent, p.warn))),
        const SizedBox(height: 10),
        LevelLine(label: 'out', value: st.hpPeak),
        if (st.mode == 'openthx' || st.mode == 'bypass') LevelLine(label: 'in', value: st.inPeak),
        const SizedBox(height: 4),
        Note(st.mode == 'openthx' || st.mode == 'bypass'
            ? (st.appName.isNotEmpty
                ? '${st.appName.toLowerCase()} volume ${(st.appVolume * 100).round()}%: applied after thx, like real thx.'
                : Platform.isLinux
                    ? "in: audio arriving on openthx. volume follows each app's slider."
                    : 'in: audio arriving on cable input. volume follows the windows slider.')
            : 'in: not used in this mode (audio bypasses openthx).'),
        if (Platform.isWindows) ...[
          const SizedBox(height: 4),
          const Note('switch openthx / real thx and compare this number. 1 db louder already sounds "better".'),
        ],
      ]),
    );

    final app = st.appName.isNotEmpty ? st.appName.toLowerCase() : 'apps';
    final via = Platform.isLinux ? 'pipewire' : 'cable';
    final out = _deviceShort(st.output);
    final path = RiceBox(
      title: 'path',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Text(switch (st.mode) {
          'thx' => '$app › thx spatial › $out',
          'bypass' => '$app › $via › $out',
          _ => '$app › $via › ${Platform.isLinux ? 'wine:thx' : 'openthx'} › $out',
        }),
        const SizedBox(height: 6),
        Note('${st.underruns} underruns · profile ${ProfileName.parse(st.profile).title.toLowerCase()}'),
      ]),
    );

    return Columns(left: _stack([thx, volume, listen, test]), right: _stack([ears, path]));
  }
}

/// Everything openTHX needs, in one box: a ring and labelled segments with a
/// part each, the selected part beside the list, every part as a tag, a fix
/// for only what is missing and, when the engine could not start, its log in
/// a terminal. Fixes that need admin rights, a download or a reboot are
/// listed in one confirm first.
class SetupBox extends StatefulWidget {
  const SetupBox({super.key, required this.engine});

  final EngineClient engine;

  @override
  State<SetupBox> createState() => _SetupBoxState();
}

class _SetupBoxState extends State<SetupBox> {
  late final setup = SetupCheck(widget.engine);
  List<SetupItem>? items;
  bool busy = false, fixing = false, admin = false, copied = false;
  Set<String> pending = const {};
  String? picked;
  Timer? _copiedTimer;
  late EngineConnection _connection = widget.engine.connection;

  /// Engine log lines that say what went wrong.
  static final _bad = RegExp(r'not found|fail|error|cannot|could not|missing', caseSensitive: false);

  /// A log line as shown: no "openthx:" prefix, "dir\..\" folded away and
  /// paths in the openTHX folder relative to it, so the usual lines fit on
  /// one line. Copy keeps the lines as the engine wrote them.
  static String _short(String line, String? root) {
    var s = line.replaceFirst(RegExp(r'^openthx:\s*'), '').replaceAll(RegExp(r'[^\\/\s]+[\\/]\.\.[\\/]'), '');
    if (root != null) s = s.replaceAll(RegExp(RegExp.escape('$root${Platform.pathSeparator}'), caseSensitive: false), '');
    return s.toLowerCase();
  }

  /// A driver that is installed but not loaded yet: all it needs is a restart.
  static bool _needsRestart(SetupItem i) => !i.ok && i.needs.length == 1 && i.needs.first == 'reboot';

  @override
  void initState() {
    super.initState();
    checkSetupAtStart = false;
    widget.engine.addListener(_engineChanged);
    _check();
  }

  @override
  void dispose() {
    widget.engine.removeListener(_engineChanged);
    _copiedTimer?.cancel();
    super.dispose();
  }

  // The engine's own item changes when it connects or stops: check again.
  void _engineChanged() {
    final c = widget.engine.connection;
    if (c == _connection) return;
    _connection = c;
    if (!busy && (c == EngineConnection.connected || c == EngineConnection.failed)) _check();
  }

  // Without a running engine its own item can only say "engine not running".
  List<SetupItem> _shown(List<SetupItem> all) => widget.engine.connection == EngineConnection.connected
      ? all
      : all.where((i) => i.name != SetupCheck.defaultOutput).toList();

  Future<void> _check() async {
    setState(() => busy = true);
    final r = await setup.check();
    if (mounted) {
      setState(() {
        items = _shown(r);
        busy = false;
      });
    }
  }

  Future<void> _fix() async {
    final todo = items!.where((i) => !i.ok && i.fix.isNotEmpty).toList();
    final needs = {for (final i in todo) ...i.needs};
    if (needs.isNotEmpty && await showDialog<bool>(context: context, builder: (_) => _FixDialog(items: todo, needs: needs)) != true) return;
    setState(() {
      busy = fixing = true;
      admin = needs.contains('admin');
      pending = {for (final i in todo) i.name};
    });
    final r = await setup.fix(items!);
    if (mounted) {
      setState(() {
        items = _shown(r);
        busy = fixing = false;
        pending = const {};
      });
    }
  }

  Future<void> _restart() async {
    final go = await showDialog<bool>(
      context: context,
      builder: (context) => RiceDialog(title: 'restart windows', children: [
        const Text('windows restarts in 10 seconds. save your work and close your apps first.', style: TextStyle(fontSize: 12)),
        const SizedBox(height: 14),
        Wrap(alignment: WrapAlignment.end, spacing: 6, runSpacing: 6, children: [
          RiceButton(label: 'cancel', quiet: true, onPressed: () => Navigator.pop(context, false)),
          RiceButton(label: 'restart', warn: true, selected: true, onPressed: () => Navigator.pop(context, true)),
        ]),
      ]),
    );
    if (go == true) await Process.run(EngineClient.sysTool('shutdown'), ['/r', '/t', '10']);
  }

  /// The headline, the status tag (warn: null for neutral) and one line on what to do.
  ({String title, String pill, bool? warn, String sub}) _summary() {
    final e = widget.engine;
    final list = items;
    if (list == null) return (title: 'checking…', pill: 'checking', warn: null, sub: 'looking at everything openthx needs.');
    if (fixing) {
      return (
        title: pending.length == 1 ? 'setting up ${pending.first}…' : 'setting up ${pending.length} parts…',
        pill: 'fixing',
        warn: true,
        sub: Platform.isLinux
            ? 'setup runs in a terminal. close it when it is done.'
            : Platform.isMacOS
                ? 'setup runs in terminal and may ask for your password. press enter there when it is done.'
                : admin
                    ? 'windows will ask for admin rights. click yes to carry on.'
                    : 'this takes a moment.',
      );
    }
    final bad = list.where((i) => !i.ok).length;
    final fixable = list.any((i) => !i.ok && i.fix.isNotEmpty);
    final parts = '$bad ${bad == 1 ? 'part needs' : 'parts need'} attention';
    if (e.connection == EngineConnection.failed) {
      return (
        title: bad > 0 ? parts : 'engine stopped',
        pill: 'stopped',
        warn: true,
        sub: fixable ? "the engine couldn't start. fix missing sets up what it needs." : "the engine couldn't start. its log below says why.",
      );
    }
    if (list.any(_needsRestart)) {
      return (
        title: 'almost there',
        pill: 'restart needed',
        warn: true,
        sub: Platform.isWindows ? 'windows picks up new audio drivers after a restart.' : 'restart your computer to finish.',
      );
    }
    if (bad > 0) {
      return (
        title: parts,
        pill: 'needs setup',
        warn: true,
        sub: fixable
            ? 'fix missing sets up only the parts marked ✗. nothing else is touched.'
            : 'the ✗ parts need fixing by hand${Platform.isLinux ? ' (setup.sh prints the lines to add)' : ''}.',
      );
    }
    return (
      title: 'all ${list.length} parts ready',
      pill: e.connection == EngineConnection.connected ? 'running' : 'ready',
      warn: false,
      sub: 'sound flows from your apps, through thx, to your headphones.',
    );
  }

  /// The summary, every part and the engine's log as it wrote it.
  Future<void> _copy() async {
    final e = widget.engine;
    final s = _summary();
    await Clipboard.setData(ClipboardData(text: [
      'openthx setup: ${s.title} (${s.pill})',
      s.sub,
      if (items case final list?) ...['', for (final i in list) '${i.ok ? '✓' : '✗'} ${i.name}  ${i.detail}'.trimRight()],
      if (e.connection == EngineConnection.failed) ...['', 'engine: ${e.error ?? 'unknown error'}', ...e.engineLog],
    ].join('\n')));
    _copiedTimer?.cancel();
    setState(() => copied = true);
    _copiedTimer = Timer(const Duration(milliseconds: 1500), () {
      if (mounted) setState(() => copied = false);
    });
  }

  Widget _label(RicePalette p, String text) => Padding(
        padding: const EdgeInsets.only(top: 12, bottom: 6),
        child: Row(children: [
          Text(text, style: TextStyle(fontSize: 11, color: p.muted)),
          const SizedBox(width: 8),
          Expanded(child: CustomPaint(painter: _DashedRule(p.line), child: const SizedBox(height: 1))),
        ]),
      );

  Widget _tap(SetupItem i, Widget child) => MouseRegion(
        cursor: SystemMouseCursors.click,
        child: GestureDetector(behavior: HitTestBehavior.opaque, onTap: () => setState(() => picked = i.name), child: child),
      );

  /// The engine's last words in a terminal: each distinct line once, in order.
  Widget _terminal(RicePalette p) {
    final e = widget.engine;
    final counts = <String, int>{};
    for (final l in e.engineLog) {
      counts[l] = (counts[l] ?? 0) + 1;
    }
    final tries = counts.isEmpty ? 1 : counts.values.reduce(math.min);
    final same = tries > 1 && counts.values.every((c) => c == tries);
    final root = EngineClient.findRoot();
    final prompt = TextSpan(text: 'PS openthx> ', style: TextStyle(color: p.muted));
    return Container(
      margin: const EdgeInsets.only(top: 12),
      decoration: BoxDecoration(color: Color.lerp(p.bg, Colors.black, 0.6), border: Border.all(color: p.line)),
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Container(
          padding: const EdgeInsets.fromLTRB(8, 2, 2, 2),
          decoration: BoxDecoration(color: p.box, border: Border(bottom: BorderSide(color: p.line))),
          child: Row(children: [
            for (var k = 0; k < 3; k++)
              Container(width: 9, height: 9, margin: const EdgeInsets.only(right: 5), decoration: BoxDecoration(shape: BoxShape.circle, color: p.line)),
            Expanded(child: Text('engine log', textAlign: TextAlign.center, style: TextStyle(fontSize: 11, color: p.muted))),
            RiceButton(label: copied ? 'copied' : 'copy', quiet: true, onPressed: _copy),
          ]),
        ),
        Padding(
          padding: const EdgeInsets.all(10),
          child: Text.rich(
              TextSpan(children: [
                prompt,
                const TextSpan(text: 'openthx engine\n'),
                if (counts.isEmpty) TextSpan(text: 'the engine printed nothing.\n', style: TextStyle(color: p.muted)),
                for (final MapEntry(key: line, value: count) in counts.entries)
                  TextSpan(
                      text: '${_short(line, root)}${!same && count > 1 ? '  ×$count' : ''}\n',
                      style: TextStyle(color: _bad.hasMatch(line) ? p.warn : p.fg)),
                if (same) TextSpan(text: '↻ tried ${tries - 1} more times, same result\n', style: TextStyle(color: p.muted)),
                prompt,
                WidgetSpan(alignment: PlaceholderAlignment.middle, child: Container(width: 7, height: 13, color: p.accent)),
              ]),
              style: const TextStyle(fontSize: 12, height: 1.6)),
        ),
      ]),
    );
  }

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final e = widget.engine;
    final list = items ?? const <SetupItem>[];
    final s = _summary();
    final failed = e.connection == EngineConnection.failed;
    final fixable = !busy && list.any((i) => !i.ok && i.fix.isNotEmpty);
    final restart = !busy && list.any(_needsRestart);
    final ready = list.where((i) => i.ok).length;
    final sel = list.where((i) => i.name == picked).firstOrNull ?? list.where((i) => !i.ok).firstOrNull ?? list.firstOrNull;

    // Red is "needs attention", including a part being fixed right now.
    Color color(SetupItem i) => i.ok ? p.accent : p.warn;
    String mark(SetupItem i) => i.ok ? '✓' : (fixing && pending.contains(i.name) ? '◌' : '✗');
    String detail(SetupItem i) => fixing && pending.contains(i.name) ? 'being set up now' : i.detail;
    final pill = switch (s.warn) { null => p.muted, true => p.warn, false => p.accent };

    final meter = Row(children: [
      SizedBox(
        width: 64,
        height: 64,
        child: CustomPaint(
          painter: _SetupRing(list.isEmpty ? [p.dim] : [for (final i in list) color(i)]),
          child: Center(
            child: Text.rich(TextSpan(children: [
              TextSpan(text: items == null ? '…' : '$ready', style: TextStyle(fontSize: 16, color: ready == list.length ? p.accent : p.warn)),
              if (items != null) TextSpan(text: '/${list.length}', style: TextStyle(fontSize: 11, color: p.muted)),
            ])),
          ),
        ),
      ),
      const SizedBox(width: 14),
      Expanded(
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Expanded(child: Text(s.title, style: TextStyle(fontSize: 15, color: p.fg))),
            const SizedBox(width: 8),
            Container(
              padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 1),
              decoration: BoxDecoration(border: Border.all(color: pill)),
              child: Text('● ${s.pill}', style: TextStyle(fontSize: 11, color: pill)),
            ),
          ]),
          const SizedBox(height: 4),
          Text(s.sub, style: TextStyle(fontSize: 12, height: 1.4, color: p.muted)),
        ]),
      ),
    ]);

    final segments = Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
      for (final (k, i) in list.indexed) ...[
        if (k > 0) const SizedBox(width: 4),
        Expanded(
          child: _tap(
            i,
            Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
              Container(height: 6, color: color(i)),
              const SizedBox(height: 4),
              Text(i.name,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 11, color: !i.ok ? p.warn : (i == sel ? p.fg : p.muted))),
            ]),
          ),
        ),
      ],
    ]);

    final side = Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
      for (final i in list)
        _tap(
          i,
          Container(
            padding: const EdgeInsets.symmetric(horizontal: 6, vertical: 4),
            decoration: BoxDecoration(
              color: i == sel ? p.accent.withValues(alpha: 0.08) : null,
              border: Border(left: BorderSide(color: i == sel ? color(i) : Colors.transparent, width: 2)),
            ),
            child: Text.rich(
                TextSpan(children: [TextSpan(text: '${mark(i)} ', style: TextStyle(color: color(i))), TextSpan(text: i.name)]),
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: const TextStyle(fontSize: 12)),
          ),
        ),
    ]);

    final actions = Wrap(spacing: 6, runSpacing: 6, children: [
      if (fixable) RiceButton(label: 'fix missing', warn: true, selected: true, onPressed: _fix),
      if (restart && Platform.isWindows) RiceButton(label: 'restart now', selected: true, onPressed: _restart),
      if (failed) RiceButton(label: 'start engine', selected: !fixable && !restart, onPressed: busy ? null : e.startEngine),
      RiceButton(label: busy ? (fixing ? 'working…' : 'checking…') : 'check again', quiet: true, onPressed: busy ? null : _check),
      RiceButton(label: copied ? 'copied' : 'copy report', quiet: true, onPressed: _copy),
    ]);

    final part = Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
      if (sel != null) ...[
        _label(p, 'this part'),
        Text('${mark(sel)} ${sel.name}', style: TextStyle(fontSize: 12, color: color(sel))),
        if (detail(sel).isNotEmpty)
          Padding(
            padding: const EdgeInsets.only(top: 2),
            child: Text(detail(sel), style: TextStyle(fontSize: 12, color: sel.ok ? p.muted : p.warn)),
          ),
        if (!sel.ok && sel.fix.isNotEmpty && fixable)
          Container(
            margin: const EdgeInsets.only(top: 8),
            padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 6),
            decoration: BoxDecoration(color: p.warn.withValues(alpha: 0.07), border: Border(left: BorderSide(color: p.warn, width: 2))),
            child: Text.rich(
                TextSpan(children: [
                  TextSpan(text: 'fix missing  ', style: TextStyle(color: p.warn)),
                  TextSpan(text: sel.fix, style: TextStyle(color: p.muted)),
                ]),
                style: const TextStyle(fontSize: 12, height: 1.4)),
          ),
      ],
      if (list.isNotEmpty) ...[
        _label(p, 'overall'),
        Wrap(spacing: 4, runSpacing: 4, children: [
          for (final i in list)
            _tap(
              i,
              Container(
                padding: const EdgeInsets.symmetric(horizontal: 6, vertical: 1),
                decoration: BoxDecoration(border: Border.all(color: i.ok ? p.line : p.warn.withValues(alpha: 0.5))),
                child: Text('${mark(i)} ${i.name}', style: TextStyle(fontSize: 11, color: i.ok ? p.muted : p.warn)),
              ),
            ),
        ]),
      ],
      const SizedBox(height: 12),
      actions,
    ]);

    return RiceBox(
      title: 'setup',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        meter,
        if (list.isNotEmpty) ...[const SizedBox(height: 12), segments],
        const SizedBox(height: 14),
        CustomPaint(painter: _DashedRule(p.line), child: const SizedBox(height: 1)),
        // The list beside the part where there is room; the segments and
        // tags pick a part too, so narrow boxes leave the list out.
        LayoutBuilder(
          builder: (context, c) => c.maxWidth >= 520 && list.isNotEmpty
              ? Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
                  SizedBox(width: 180, child: Padding(padding: const EdgeInsets.only(top: 10), child: side)),
                  const SizedBox(width: 12),
                  Expanded(
                    child: Container(
                      padding: const EdgeInsets.only(left: 12),
                      decoration: BoxDecoration(border: Border(left: BorderSide(color: p.line))),
                      child: part,
                    ),
                  ),
                ])
              : part,
        ),
        if (failed) _terminal(p),
      ]),
    );
  }
}

/// The setup ring: one arc per part, a small gap between them.
class _SetupRing extends CustomPainter {
  _SetupRing(this.colors);

  final List<Color> colors;

  @override
  void paint(Canvas canvas, Size size) {
    final n = colors.length;
    final gap = n > 1 ? 0.12 : 0.0, sweep = 2 * math.pi / n;
    final rect = Rect.fromCircle(center: size.center(Offset.zero), radius: size.shortestSide / 2 - 3);
    for (final (k, c) in colors.indexed) {
      final paint = Paint()
        ..color = c
        ..style = PaintingStyle.stroke
        ..strokeWidth = 6;
      canvas.drawArc(rect, -math.pi / 2 + k * sweep + gap / 2, sweep - gap, false, paint);
    }
  }

  @override
  bool shouldRepaint(_SetupRing old) => true;
}

// ---- Settings ------------------------------------------------------------------------

/// Start with the system, Razer import, quit, THX restart and the setup check.
class SettingsPage extends StatelessWidget {
  const SettingsPage({super.key, required this.engine});

  final EngineClient engine;

  @override
  Widget build(BuildContext context) {
    final system = RiceBox(
      title: 'system',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        _row(context, Platform.isWindows ? 'start with windows' : 'start with login', StartWithWindows(engine: engine)),
        Note(!Platform.isWindows
            ? 'on: the engine also starts at every login. either way it keeps running when this window closes; opening openthx again finds it. quit stops it.'
            : 'on: the engine also starts with windows. either way it keeps running when this window closes (tray). quit stops it.'),
        const SizedBox(height: 6),
        _row(context, 'import razer thx settings', RiceButton(label: 'import', onPressed: engine.importRazer)),
        _row(context, 'quit openthx (stops audio processing)', RiceButton(label: 'quit', onPressed: () => quitOpenThx(engine)),
            last: !Platform.isWindows),
        if (Platform.isWindows) ...[const SizedBox(height: 8), RestartThxButton(engine: engine)],
      ]),
    );
    return Columns(left: _stack([system]), right: _stack([SetupBox(engine: engine)]));
  }
}

/// rofi-style list of the output devices, framed in the accent border.
class _DevicePanel extends StatelessWidget {
  const _DevicePanel({required this.engine, required this.onPicked});

  final EngineClient engine;
  final VoidCallback onPicked;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final st = engine.status;
    return Container(
      margin: const EdgeInsets.fromLTRB(0, 6, 0, 4),
      padding: const EdgeInsets.all(6),
      decoration: BoxDecoration(color: p.win, border: Border.all(color: p.accent, width: 2)),
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        for (final o in st.outputs)
          _PanelRow(
            name: o.toLowerCase(),
            sub: o == st.output ? 'in use' : '',
            selected: o == st.output,
            onPressed: () {
              onPicked();
              if (o != st.output) engine.setOutput(o);
            },
          ),
        if (st.outputs.isEmpty) const Padding(padding: EdgeInsets.all(8), child: Note('no output devices found.')),
      ]),
    );
  }
}

class _PanelRow extends StatelessWidget {
  const _PanelRow({required this.name, required this.sub, required this.selected, required this.onPressed});

  final String name;
  final String sub;
  final bool selected;
  final VoidCallback onPressed;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final fg = selected ? p.bg : p.fg;
    return Semantics(
      button: true,
      selected: selected,
      child: MouseRegion(
        cursor: SystemMouseCursors.click,
        child: GestureDetector(
          onTap: onPressed,
          child: Container(
            constraints: const BoxConstraints(minHeight: 40),
            margin: const EdgeInsets.only(bottom: 3),
            padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 6),
            color: selected ? p.accent : Colors.transparent,
            child: Row(children: [
              Expanded(
                  child: Text('${selected ? '›' : ' '} $name',
                      overflow: TextOverflow.ellipsis, style: TextStyle(color: fg, fontWeight: selected ? FontWeight.w700 : FontWeight.w400))),
              const SizedBox(width: 12),
              Text(sub, style: TextStyle(fontSize: 11, color: fg.withValues(alpha: 0.8))),
            ]),
          ),
        ),
      ),
    );
  }
}

class _ListenRow extends StatelessWidget {
  const _ListenRow({required this.name, required this.sub, required this.selected, required this.onPressed});

  final String name;
  final String sub;
  final bool selected;
  final VoidCallback? onPressed;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final fg = onPressed == null ? p.muted : (selected ? p.bg : p.fg);
    return Semantics(
      button: true,
      selected: selected,
      enabled: onPressed != null,
      child: MouseRegion(
        cursor: onPressed != null ? SystemMouseCursors.click : SystemMouseCursors.basic,
        child: GestureDetector(
          onTap: onPressed,
          child: Container(
            constraints: const BoxConstraints(minHeight: 44),
            padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 6),
            decoration: BoxDecoration(color: selected ? p.accent : null, border: Border.all(color: selected ? p.accent : p.line)),
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Text('${selected ? '›' : ' '} $name', style: TextStyle(fontWeight: FontWeight.w700, color: fg)),
              Text('  $sub', style: TextStyle(fontSize: 11, color: fg.withValues(alpha: 0.8))),
            ]),
          ),
        ),
      ),
    );
  }
}

/// cava-style bars of the headphone level over the last ~10 s, newest right.
class CavaBars extends CustomPainter {
  CavaBars(List<double> db, this.color, this.clip) : db = List.of(db);

  final List<double> db;
  final Color color;
  final Color clip;

  @override
  void paint(Canvas canvas, Size size) {
    const gap = 3.0;
    final w = (size.width - gap * (db.length - 1)) / db.length;
    for (var i = 0; i < db.length; i++) {
      final f = ((db[i] + 60) / 60).clamp(0.03, 1.0);
      final h = size.height * f;
      canvas.drawRect(Rect.fromLTWH(i * (w + gap), size.height - h, w, h), Paint()..color = f > 0.95 ? clip : color);
    }
  }

  @override
  bool shouldRepaint(CavaBars old) => true;
}

class LevelLine extends StatelessWidget {
  const LevelLine({super.key, required this.label, required this.value});

  final String label;
  final double value;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final db = 20 * math.log(math.max(value, 1e-5)) / math.ln10;
    final fill = ((db + 60) / 60).clamp(0.0, 1.0);
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 3),
      child: Row(children: [
        SizedBox(width: 40, child: Text(label, style: TextStyle(fontSize: 12, color: p.muted))),
        Expanded(
          child: Container(
            height: 8,
            color: p.dim,
            child: FractionallySizedBox(
              alignment: Alignment.centerLeft,
              widthFactor: fill,
              child: Container(color: fill > 0.95 ? p.warn : p.accent),
            ),
          ),
        ),
        SizedBox(
          width: 84,
          child: Text(value <= 1e-5 ? '—' : '${db.toStringAsFixed(1)} db', textAlign: TextAlign.right, style: const TextStyle(fontSize: 12)),
        ),
      ]),
    );
  }
}

/// Restarts Razer THX's service and Windows Audio (asks for admin rights).
class RestartThxButton extends StatefulWidget {
  const RestartThxButton({super.key, required this.engine});

  final EngineClient engine;

  @override
  State<RestartThxButton> createState() => _RestartThxButtonState();
}

class _RestartThxButtonState extends State<RestartThxButton> {
  String? message;

  Future<void> _restart({required bool full}) async {
    setState(() => message = full ? 'approve the windows prompt. sound stops for a few seconds.' : 'approve the windows prompt.');
    final error = await widget.engine.restartThx(full: full);
    if (!mounted) return;
    setState(() => message = error?.toLowerCase() ??
        (full
            ? 'razer thx and windows audio restarted. press pause and play in your music app to resume.'
            : 'razer thx restarted. if it still has no effect, pause and play, or use full audio restart.'));
  }

  @override
  Widget build(BuildContext context) {
    final busy = widget.engine.restartingThx;
    return Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
      Wrap(spacing: 6, runSpacing: 6, children: [
        RiceButton(label: busy ? 'restarting…' : 'restart razer thx', warn: true, onPressed: busy ? null : () => _restart(full: false)),
        RiceButton(label: 'full audio restart', quiet: true, onPressed: busy ? null : () => _restart(full: true)),
      ]),
      const SizedBox(height: 6),
      Note(message ?? 'if real thx is not taking effect. full restart also restarts windows audio; playing apps need pause/play after.'),
    ]);
  }
}


/// One confirm for the fixes that need admin rights, a download or a reboot.
class _FixDialog extends StatelessWidget {
  const _FixDialog({required this.items, required this.needs});

  final List<SetupItem> items;
  final Set<String> needs;

  @override
  Widget build(BuildContext context) => RiceDialog(title: 'fix setup', children: [
        for (final i in items) Padding(padding: const EdgeInsets.symmetric(vertical: 2), child: Text('› ${i.name}: ${i.fix}', style: const TextStyle(fontSize: 12))),
        const SizedBox(height: 8),
        Note([
          if (needs.contains('download')) 'downloads files',
          if (needs.contains('admin')) Platform.isLinux ? 'asks for your sudo password' : 'asks for admin rights',
          if (needs.contains('reboot')) 'may need a reboot',
        ].join(' · ')),
        const SizedBox(height: 14),
        Wrap(alignment: WrapAlignment.end, spacing: 6, runSpacing: 6, children: [
          RiceButton(label: 'cancel', quiet: true, onPressed: () => Navigator.pop(context, false)),
          RiceButton(label: 'fix', warn: true, selected: true, onPressed: () => Navigator.pop(context, true)),
        ]),
      ]);
}

/// Start the engine at logon, so openTHX processes audio without its window
/// (a Run entry on Windows, a systemd user unit on Linux).
class StartWithWindows extends StatefulWidget {
  const StartWithWindows({super.key, required this.engine});

  final EngineClient engine;

  @override
  State<StartWithWindows> createState() => _StartWithWindowsState();
}

class _StartWithWindowsState extends State<StartWithWindows> {
  bool? on;

  @override
  void initState() {
    super.initState();
    widget.engine.startsWithWindows().then((v) {
      if (mounted) setState(() => on = v);
    });
  }

  @override
  Widget build(BuildContext context) {
    return RiceButton(
      label: on == true ? 'on' : 'off',
      selected: on == true,
      semanticLabel: Platform.isWindows ? 'Start openTHX with Windows' : 'Start openTHX at login',
      onPressed: on == null
          ? null
          : () async {
              await widget.engine.setStartWithWindows(!on!);
              final v = await widget.engine.startsWithWindows();
              if (mounted) setState(() => on = v);
            },
    );
  }
}

// ---- Apps: application mixer ---------------------------------------------------------

String _appName(AppMode a) => (a.game.isNotEmpty ? a.game : (a.title.isNotEmpty ? a.title : a.name)).toLowerCase();

/// Short lowercase label of an app mode (Waybar, notifications, tags).
String modeLabel(String mode) => switch (mode) {
      'IMM' => 'env',
      'COM' => 'comp',
      _ => mode.toLowerCase(),
    };

/// Razer-style app list: stereo or THX Spatial for every app, plus the
/// THX modes a game really has (the engine lists only those).
class AppsPage extends StatefulWidget {
  const AppsPage({super.key, required this.engine});

  final EngineClient engine;

  static const _order = [('stereo', 'stereo'), ('spatial', 'spatial'), ('IMM', 'environmental'), ('COM', 'competitive')];

  @override
  State<AppsPage> createState() => _AppsPageState();
}

class _AppsPageState extends State<AppsPage> {
  /// Whether the idle apps are shown; kept while the app runs.
  static bool idleOpen = false;

  /// Apps whose logo file is known to exist (`profiles/icons/EXE.png`, saved
  /// by the engine from the program's own icon).
  static final Set<String> _withLogo = {};

  File? _logo(String exe) {
    // A plain file name, never a path, a drive (C:x) or a Windows device name.
    if (exe.isEmpty || exe.length > 255 || exe.startsWith('.') || RegExp(r'[\x00-\x1f\x7f/\\:<>"|?*]').hasMatch(exe)) return null;
    if (RegExp(r'^(con|prn|aux|nul|com\d|lpt\d)(\.|$)', caseSensitive: false).hasMatch(exe)) return null;
    final root = EngineClient.root;
    if (root == null) return null;
    final f = File([root, 'profiles', 'icons', '$exe.png'].join(Platform.pathSeparator));
    if (_withLogo.contains(exe) || f.existsSync()) {
      _withLogo.add(exe);
      return f;
    }
    return null;
  }

  Widget _row(BuildContext context, AppMode a, {required bool last}) {
    final p = Rice.of(context);
    final engine = widget.engine;
    final logo = _logo(a.name);
    return DashedRow(last: last, children: [
      Container(
        width: 26,
        height: 26,
        alignment: Alignment.center,
        decoration: BoxDecoration(border: Border.all(color: p.accent)),
        child: logo != null
            ? Image.file(logo, width: 20, height: 20, fit: BoxFit.contain, filterQuality: FilterQuality.medium, gaplessPlayback: true)
            : Text(_appName(a).isEmpty ? '?' : _appName(a)[0], style: TextStyle(fontSize: 12, fontWeight: FontWeight.w700, color: p.accent)),
      ),
      const SizedBox(width: 12),
      SizedBox(
        width: 190,
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, mainAxisSize: MainAxisSize.min, children: [
          Text(_appName(a),
              overflow: TextOverflow.ellipsis,
              style: TextStyle(color: a.active ? p.accent : p.fg, fontWeight: a.active ? FontWeight.w700 : FontWeight.w400)),
          // The engine's capture watchdog: what is going on, rather than a guess.
          if (a.active && a.capture != 'ok')
            Text(a.capture == 'reconnecting' ? 'reconnecting audio…' : 'no sound coming in',
                overflow: TextOverflow.ellipsis, style: TextStyle(fontSize: 10, color: p.warn)),
        ]),
      ),
      SizedBox(width: 70, child: a.active ? MiniLevel(value: a.peak) : null),
      const SizedBox(width: 12),
      // The app's own volume (the system's mixer slider for it), while it plays.
      SizedBox(
        width: 180,
        child: a.active && a.volume != null
            ? VolumeBar(
                value: a.volume!,
                count: 21,
                height: 16,
                semantic: '${_appName(a)} volume',
                onChanged: (v) => engine.setVolume('app', v, app: a.name),
              )
            : null,
      ),
      const SizedBox(width: 12),
      Expanded(
        child: Wrap(spacing: 6, runSpacing: 6, children: [
          for (final (m, label) in AppsPage._order.where((m) => a.modes.contains(m.$1)))
            RiceButton(
              label: label,
              selected: a.mode == m,
              semanticLabel: '${_appName(a)} $label',
              onPressed: () => engine.setAppMode(a.name, m),
            ),
        ]),
      ),
      SizedBox(
        width: 30,
        child: a.active
            ? null
            : RiceButton(label: '×', quiet: true, size: const Size(30, 30), semanticLabel: 'Remove ${_appName(a)}', onPressed: () => engine.removeApp(a.name)),
      ),
    ]);
  }

  @override
  Widget build(BuildContext context) {
    final st = widget.engine.status;
    final playing = st.apps.where((a) => a.active).toList();
    final idle = st.apps.where((a) => !a.active).toList();
    return Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
      const Note("each app runs its own thx instance. games in thx's list also offer their game profiles."),
      const SizedBox(height: 12),
      RiceBox(
        title: 'playing',
        child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
          for (final (i, a) in playing.indexed) _row(context, a, last: i == playing.length - 1),
          if (playing.isEmpty && (st.mode == 'thx' || st.mode == 'other')) ...[
            // Apps play elsewhere, so openthx sees none of them.
            Padding(
              padding: const EdgeInsets.symmetric(vertical: 6),
              child: Note(
                  st.mode == 'thx'
                      ? 'windows output is speakers (thx spatial): apps play through razer thx, not openthx.'
                      : '${Platform.isWindows ? 'windows' : 'default'} output is "${st.defaultOutput}": apps do not play through openthx.',
                  color: Rice.of(context).warn),
            ),
            Align(alignment: Alignment.centerLeft, child: RiceButton(label: 'switch to openthx', onPressed: () => widget.engine.setMode('openthx'))),
          ] else if (playing.isEmpty)
            const Padding(padding: EdgeInsets.symmetric(vertical: 6), child: Note('nothing playing through openthx.')),
        ]),
      ),
      if (idle.isNotEmpty) ...[
        const SizedBox(height: 12),
        Align(
          alignment: Alignment.centerLeft,
          child: FoldButton(label: 'idle · ${idle.length}', open: idleOpen, onPressed: () => setState(() => idleOpen = !idleOpen)),
        ),
        if (idleOpen) ...[
          const SizedBox(height: 12),
          Opacity(
            opacity: 0.5,
            child: RiceBox(
              title: 'idle',
              child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
                for (final (i, a) in idle.indexed) _row(context, a, last: i == idle.length - 1),
              ]),
            ),
          ),
        ],
      ],
    ]);
  }
}

/// A small level bar for one app: 8 cells lit from its peak (-60..0 dBFS).
class MiniLevel extends StatelessWidget {
  const MiniLevel({super.key, required this.value});

  final double value;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final db = 20 * math.log(math.max(value, 1e-5)) / math.ln10;
    final lit = (((db + 60) / 60).clamp(0.0, 1.0) * 8).round();
    return Row(mainAxisSize: MainAxisSize.min, children: [
      for (var i = 0; i < 8; i++) ...[
        Container(width: 4, height: 14, color: i < lit ? p.accent : p.line),
        if (i < 7) const SizedBox(width: 1),
      ],
    ]);
  }
}

/// A chevron drawn with lines (no icon font): right, or down when `down`.
class ChevronPainter extends CustomPainter {
  ChevronPainter(this.color, this.down);

  final Color color;
  final bool down;

  @override
  void paint(Canvas canvas, Size s) {
    final paint = Paint()
      ..color = color
      ..strokeWidth = 1.8
      ..style = PaintingStyle.stroke
      ..strokeCap = StrokeCap.square;
    final path = Path();
    if (down) {
      path.moveTo(s.width * 0.2, s.height * 0.35);
      path.lineTo(s.width * 0.5, s.height * 0.65);
      path.lineTo(s.width * 0.8, s.height * 0.35);
    } else {
      path.moveTo(s.width * 0.35, s.height * 0.2);
      path.lineTo(s.width * 0.65, s.height * 0.5);
      path.lineTo(s.width * 0.35, s.height * 0.8);
    }
    canvas.drawPath(path, paint);
  }

  @override
  bool shouldRepaint(ChevronPainter old) => old.color != color || old.down != down;
}

/// A short square button with a chevron cell: shows or hides a section.
class FoldButton extends StatefulWidget {
  const FoldButton({super.key, required this.label, required this.open, required this.onPressed});

  final String label;
  final bool open;
  final VoidCallback onPressed;

  @override
  State<FoldButton> createState() => _FoldButtonState();
}

class _FoldButtonState extends State<FoldButton> {
  bool hover = false;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final fg = hover ? p.bg : p.accent;
    return Semantics(
      button: true,
      expanded: widget.open,
      label: widget.label,
      child: MouseRegion(
        cursor: SystemMouseCursors.click,
        onEnter: (_) => setState(() => hover = true),
        onExit: (_) => setState(() => hover = false),
        child: GestureDetector(
          onTap: widget.onPressed,
          child: Container(
            height: 30,
            decoration: BoxDecoration(color: hover ? p.accent : p.box, border: Border.all(color: p.accent)),
            child: Row(mainAxisSize: MainAxisSize.min, children: [
              Container(
                width: 28,
                height: 28,
                alignment: Alignment.center,
                decoration: BoxDecoration(border: Border(right: BorderSide(color: fg))),
                child: CustomPaint(size: const Size(12, 12), painter: ChevronPainter(fg, widget.open)),
              ),
              Padding(padding: const EdgeInsets.symmetric(horizontal: 12), child: Text(widget.label, style: TextStyle(fontSize: 12, color: fg))),
            ]),
          ),
        ),
      ),
    );
  }
}

// ---- EQ ------------------------------------------------------------------------------

class EqPage extends StatelessWidget {
  const EqPage({super.key, required this.editor});

  final SettingsEditor editor;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final s = editor.settings;
    if (s == null) return const RiceBox(title: 'global eq', child: Note('loading settings…'));
    final gains = [for (final g in s.eq) g.round().clamp(EqProfile.minDb, EqProfile.maxDb)];
    final store = editor.profiles;
    final current = store.current;

    final profiles = RiceBox(
      title: 'profiles',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        for (var i = 0; i < store.profiles.length; i++)
          _ProfileRow(
            name: store.profiles[i].name.toLowerCase(),
            selected: i == store.selected,
            semanticLabel: '${store.profiles[i].name} EQ profile${i == store.selected ? ', selected' : ''}',
            onPressed: () => editor.selectProfile(i),
          ),
        const SizedBox(height: 10),
        Wrap(spacing: 6, runSpacing: 6, children: [
          SquareButton('↑', semanticLabel: 'Move up', onPressed: store.selected == 0 ? null : () => editor.moveProfile(-1)),
          SquareButton('↓',
              semanticLabel: 'Move down', onPressed: store.selected == store.profiles.length - 1 ? null : () => editor.moveProfile(1)),
          SquareButton('+', semanticLabel: 'New custom EQ profile', onPressed: editor.addProfile),
          SquareButton(
            '✎',
            semanticLabel: 'Rename',
            onPressed: current.builtIn
                ? null
                : () async {
                    final name = await showDialog<String>(context: context, builder: (_) => RenameDialog(initial: current.name));
                    if (name != null) editor.renameProfile(name);
                  },
          ),
          SquareButton(
            '×',
            semanticLabel: 'Delete',
            onPressed: current.builtIn
                ? null
                : () async {
                    final ok = await showDialog<bool>(context: context, builder: (_) => DeleteDialog(name: current.name));
                    if (ok == true) editor.deleteProfile();
                  },
          ),
        ]),
      ]),
    );

    const levels = EqProfile.maxDb - EqProfile.minDb + 1; // 25 cells, +12 at the top
    Widget column(int band) {
      final v = gains[band];
      return Column(children: [
        for (var k = 0; k < levels; k++)
          Builder(builder: (context) {
            final db = EqProfile.maxDb - k;
            final lit = v >= 0 ? (db >= 0 && db <= v) : (db <= 0 && db >= v);
            return Expanded(
              child: Semantics(
                button: true,
                label: '${bandLabels[band]} Hz $db dB',
                child: MouseRegion(
                  cursor: SystemMouseCursors.click,
                  child: GestureDetector(
                    onTap: () {
                      if (db != v) editor.setBand(band, db);
                    },
                    child: Container(
                      margin: const EdgeInsets.only(bottom: 1),
                      color: lit ? (db == v ? p.fg : p.accent) : (db == 0 ? p.line : p.dim),
                    ),
                  ),
                ),
              ),
            );
          }),
      ]);
    }

    final eq = RiceBox(
      title: 'global eq · ${current.name.toLowerCase()}',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        SizedBox(
          height: 250,
          child: Row(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
            SizedBox(
              width: 38,
              child: Column(
                mainAxisAlignment: MainAxisAlignment.spaceBetween,
                crossAxisAlignment: CrossAxisAlignment.end,
                children: [for (final t in ['+12', '+6', '0', '-6', '-12']) Text(t, style: TextStyle(fontSize: 10, color: p.muted))],
              ),
            ),
            for (var b = 0; b < 10; b++) ...[const SizedBox(width: 6), Expanded(child: column(b))],
          ]),
        ),
        const SizedBox(height: 6),
        Row(children: [
          const SizedBox(width: 38),
          for (var b = 0; b < 10; b++) ...[
            const SizedBox(width: 6),
            Expanded(
              child: Column(children: [
                Text('${gains[b] > 0 ? '+' : ''}${gains[b]}', style: TextStyle(fontSize: 11, color: p.accent)),
                Text(bandLabels[b], style: TextStyle(fontSize: 11, color: p.muted)),
              ]),
            ),
          ],
        ]),
      ]),
    );

    final effects = RiceBox(
      title: 'effects',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        for (final (effect, label) in const [
          (Effect.bass, 'bass boost'),
          (Effect.normalization, 'normalization'),
          (Effect.vocal, 'vocal clarity'),
        ])
          EffectRow(editor: editor, effect: effect, label: label),
      ]),
    );
    return Columns(left: _stack([profiles]), right: _stack([eq, effects]), leftWidth: 200);
  }
}

class _ProfileRow extends StatelessWidget {
  const _ProfileRow({required this.name, required this.selected, required this.semanticLabel, required this.onPressed});

  final String name;
  final bool selected;
  final String semanticLabel;
  final VoidCallback onPressed;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    return Semantics(
      button: true,
      selected: selected,
      label: semanticLabel,
      child: MouseRegion(
        cursor: SystemMouseCursors.click,
        child: GestureDetector(
          onTap: onPressed,
          child: Container(
            constraints: const BoxConstraints(minHeight: 32),
            padding: const EdgeInsets.symmetric(horizontal: 8),
            alignment: Alignment.centerLeft,
            color: selected ? p.accent : Colors.transparent,
            child: Text('${selected ? '›' : ' '} $name',
                overflow: TextOverflow.ellipsis,
                style: TextStyle(color: selected ? p.bg : p.fg, fontWeight: selected ? FontWeight.w700 : FontWeight.w400)),
          ),
        ),
      ),
    );
  }
}

/// One effect: name, − / level bar / +, value, on/off. Razer's knob takes
/// whole numbers 10..100; off is the switch.
class EffectRow extends StatelessWidget {
  const EffectRow({super.key, required this.editor, required this.effect, required this.label});

  final SettingsEditor editor;
  final Effect effect;
  final String label;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final s = editor.settings!;
    final on = s.effectOn(effect);
    final level = (s.effectLevel(effect) * 100).round().clamp(EffectValue.min, EffectValue.max);
    void set(int v) {
      if (v != level) editor.setEffect(effect, value: v.clamp(EffectValue.min, EffectValue.max));
    }

    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 6),
      child: Row(children: [
        SizedBox(width: 140, child: Text(label)),
        SquareButton('−', semanticLabel: '$label down one', onPressed: level > EffectValue.min ? () => set(level - 1) : null),
        const SizedBox(width: 8),
        Expanded(child: LevelBar(value: level, on: on, onChanged: set, semantic: '$label level')),
        const SizedBox(width: 8),
        SquareButton('+', semanticLabel: '$label up one', onPressed: level < EffectValue.max ? () => set(level + 1) : null),
        SizedBox(width: 44, child: Text('$level', textAlign: TextAlign.right, style: TextStyle(color: on ? p.accent : p.muted))),
        const SizedBox(width: 10),
        SizedBox(
          width: 46,
          child: RiceButton(label: on ? 'on' : 'off', selected: on, semanticLabel: label, onPressed: () => editor.setEffect(effect, on: !on)),
        ),
      ]),
    );
  }
}


/// Square dialog frame with the accent border, like a floating Hyprland window.
class RiceDialog extends StatelessWidget {
  const RiceDialog({super.key, required this.title, required this.children});

  final String title;
  final List<Widget> children;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    return Dialog(
      backgroundColor: p.win,
      elevation: 0,
      shape: RoundedRectangleBorder(borderRadius: BorderRadius.zero, side: BorderSide(color: p.accent, width: 2)),
      child: ConstrainedBox(
        constraints: const BoxConstraints(maxWidth: 420),
        child: Padding(
          padding: const EdgeInsets.fromLTRB(12, 6, 12, 12),
          child: RiceBox(
            title: title,
            child: Column(mainAxisSize: MainAxisSize.min, crossAxisAlignment: CrossAxisAlignment.stretch, children: children),
          ),
        ),
      ),
    );
  }
}

/// Rename a custom EQ profile; Razer's field takes at most 25 characters.
class RenameDialog extends StatefulWidget {
  const RenameDialog({super.key, required this.initial});

  final String initial;

  @override
  State<RenameDialog> createState() => _RenameDialogState();
}

class _RenameDialogState extends State<RenameDialog> {
  late final controller = TextEditingController(text: widget.initial)..selection = TextSelection(baseOffset: 0, extentOffset: widget.initial.length);

  @override
  void dispose() {
    controller.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    void done() => Navigator.pop(context, controller.text);
    return RiceDialog(title: 'rename', children: [
      TextField(
        controller: controller,
        autofocus: true,
        maxLength: EqProfileStore.maxNameLength,
        onSubmitted: (_) => done(),
        decoration: _fieldDecoration(Rice.of(context)),
      ),
      const SizedBox(height: 8),
      Wrap(alignment: WrapAlignment.end, spacing: 6, runSpacing: 6, children: [
        RiceButton(label: 'cancel', quiet: true, onPressed: () => Navigator.pop(context)),
        RiceButton(label: 'save', selected: true, onPressed: done),
      ]),
    ]);
  }
}

/// Razer asks before deleting a custom EQ profile.
class DeleteDialog extends StatelessWidget {
  const DeleteDialog({super.key, required this.name});

  final String name;

  @override
  Widget build(BuildContext context) => RiceDialog(title: 'delete eq profile', children: [
        Text(name.toLowerCase(), style: const TextStyle(fontSize: 16, fontWeight: FontWeight.w700)),
        const SizedBox(height: 14),
        Wrap(alignment: WrapAlignment.end, spacing: 6, runSpacing: 6, children: [
          RiceButton(label: 'cancel', quiet: true, onPressed: () => Navigator.pop(context, false)),
          RiceButton(label: 'delete', warn: true, selected: true, onPressed: () => Navigator.pop(context, true)),
        ]),
      ]);
}

// ---- Calibration ---------------------------------------------------------------------

class CalibrationPage extends StatefulWidget {
  const CalibrationPage({super.key, required this.editor});

  final SettingsEditor editor;

  @override
  State<CalibrationPage> createState() => _CalibrationPageState();
}

class _CalibrationPageState extends State<CalibrationPage> {
  int selected = 2; // centre, as Razer opens

  static const names = Calibration.names;
  static const short = Calibration.short;

  static String _db(num v) => '${v > 0 ? '+' : ''}${v.round()}';

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final editor = widget.editor;
    final engine = editor.engine;
    final s = editor.settings;
    if (s == null) return const RiceBox(title: 'calibration', child: Note('loading settings…'));
    final speakers = s.speakers;
    if (speakers.isEmpty) return const RiceBox(title: 'calibration', child: Note('this profile has no speaker layout.'));
    final sel = speakers.firstWhere((x) => x.channel == selected, orElse: () => speakers.first);
    final ch = sel.channel.clamp(0, 7);
    final distance = (speakers.first.range * 100).round().clamp(0, 100);
    final testing = engine.status.testChannel >= 0;

    final ring = RiceBox(
      title: 'calibration',
      child: Center(
        child: SizedBox(
          width: 400,
          height: 400,
          child: Stack(clipBehavior: Clip.none, children: [
            Positioned.fill(child: CustomPaint(painter: _Rings(p.line))),
            Positioned(
              left: 172,
              top: 172,
              child: Container(
                width: 56,
                height: 56,
                alignment: Alignment.center,
                decoration: BoxDecoration(shape: BoxShape.circle, border: Border.all(color: p.accent, width: 2)),
                child: const Note('you'),
              ),
            ),
            for (final sp in speakers)
              if (sp.channel != 3) ..._speaker(sp, sp.channel == sel.channel, p), // the subwoofer has no position
          ]),
        ),
      ),
    );

    final (lo, hi) = Calibration.sectors[ch];
    void turn(double d) => editor.edit((x) => x.setSpeakerAzimuth(sel.channel, (sel.azimuth + d).clamp(lo, hi).roundToDouble()));
    final gain = sel.gainDb.round().clamp(Calibration.minGainDb.round(), Calibration.maxGainDb.round());
    final speaker = RiceBox(
      title: 'speaker · ${short[ch].toLowerCase()}',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        if (sel.channel != 3) ...[
          _row(
            context,
            'angle',
            Row(mainAxisSize: MainAxisSize.min, children: [
              SquareButton('«', semanticLabel: 'Rotate left 10 degrees', onPressed: sel.azimuth > lo ? () => turn(-10) : null),
              const SizedBox(width: 4),
              SquareButton('‹', semanticLabel: 'Rotate left 1 degree', onPressed: sel.azimuth > lo ? () => turn(-1) : null),
              SizedBox(width: 58, child: Text('${sel.azimuth.round()}°', textAlign: TextAlign.center)),
              SquareButton('›', semanticLabel: 'Rotate right 1 degree', onPressed: sel.azimuth < hi ? () => turn(1) : null),
              const SizedBox(width: 4),
              SquareButton('»', semanticLabel: 'Rotate right 10 degrees', onPressed: sel.azimuth < hi ? () => turn(10) : null),
            ]),
            last: true,
          ),
          Note('this speaker only · ${lo.round()}° to ${hi.round()}°, as in razer'),
          const SizedBox(height: 10),
        ],
        Text.rich(TextSpan(children: [
          const TextSpan(text: 'volume '),
          TextSpan(text: '${_db(gain)} db', style: TextStyle(color: p.accent)),
        ])),
        const SizedBox(height: 6),
        SegBar(
          count: 19,
          lit: (i) => i - 6 <= gain,
          mark: gain + 6,
          semantic: (i) => '${names[ch]} volume ${i - 6} dB',
          pick: (i) {
            if (i - 6 != gain) editor.edit((x) => x.setSpeakerGain(sel.channel, (i - 6).toDouble()));
          },
        ),
        const SizedBox(height: 3),
        _scale(p, ['-6', '0', '+12']),
      ]),
    );

    final dist = RiceBox(
      title: 'distance · all speakers',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Text.rich(TextSpan(children: [
          const TextSpan(text: 'moves every speaker together '),
          TextSpan(text: '$distance', style: TextStyle(color: p.accent)),
        ])),
        const SizedBox(height: 6),
        SegBar(
          count: 101,
          lit: (i) => i <= distance,
          mark: distance,
          semantic: (i) => 'Distance $i',
          pick: (i) {
            if (i != distance) editor.edit((x) => x.setDistance(i / 100));
          },
        ),
        const SizedBox(height: 3),
        _scale(p, ['0', '100']),
      ]),
    );

    final output = RiceBox(
      title: 'output · ${_deviceShort(engine.status.output)}',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Row(children: [
          RiceButton(
              label: 'test', selected: true, semanticLabel: 'Test ${names[ch]}', onPressed: () => engine.testSpeakers(sel.channel)),
          const SizedBox(width: 8),
          RiceButton(
            label: testing ? 'stop' : 'test all',
            semanticLabel: 'Play a test sound on every speaker',
            onPressed: () => testing ? engine.stopTest() : engine.testSpeakers(),
          ),
          const Spacer(),
          RiceButton(label: 'reset', semanticLabel: 'Reset calibration to defaults', onPressed: () => editor.edit((x) => x.resetCalibration())),
        ]),
        const SizedBox(height: 8),
        const Note('picking a speaker plays its test sound. auto-saves; reset restores thx defaults.'),
      ]),
    );
    return Columns(left: _stack([ring]), right: _stack([speaker, dist, output]), leftWidth: 440);
  }

  Widget _scale(RicePalette p, List<String> labels) => Row(
        mainAxisAlignment: MainAxisAlignment.spaceBetween,
        children: [for (final t in labels) Text(t, style: TextStyle(fontSize: 10, color: p.muted))],
      );

  List<Widget> _speaker(Speaker sp, bool isSelected, RicePalette p) {
    final r = 170 - (100 - (sp.range * 100).clamp(0, 100)) * 0.9;
    final a = sp.azimuth * math.pi / 180;
    final x = 200 + r * math.sin(a), y = 200 - r * math.cos(a);
    final ch = sp.channel.clamp(0, 7);
    return [
      Positioned(
        left: x - 18,
        top: y - 26,
        child: SpeakerIcon(
          label: short[ch].toLowerCase(),
          selected: isSelected,
          semanticLabel: '${names[ch]} speaker, ${_db(sp.gainDb)} dB',
          // As in Razer's map: picking a speaker also plays its test sound.
          onPressed: () {
            setState(() => selected = sp.channel);
            widget.editor.engine.testSpeakers(sp.channel);
          },
        ),
      ),
      Positioned(left: x + 22, top: y - 28, child: Text(_db(sp.gainDb), style: TextStyle(fontSize: 10, color: p.muted))),
    ];
  }
}

/// A bookshelf speaker on the ring, drawn (no image file): the cabinet
/// filled in the accent when selected, in the box colour otherwise, with
/// its tweeter and woofer, and the channel's short name under it.
class SpeakerIcon extends StatelessWidget {
  const SpeakerIcon({super.key, required this.label, required this.selected, required this.onPressed, this.semanticLabel});

  final String label;
  final bool selected;
  final VoidCallback onPressed;
  final String? semanticLabel;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    return Semantics(
      button: true,
      selected: selected,
      label: semanticLabel ?? label,
      child: GestureDetector(
        onTap: onPressed,
        behavior: HitTestBehavior.opaque,
        child: MouseRegion(
          cursor: SystemMouseCursors.click,
          child: SizedBox(
            width: 36,
            height: 66,
            child: Column(mainAxisSize: MainAxisSize.min, children: [
              CustomPaint(size: const Size(36, 48), painter: _SpeakerPainter(p, selected)),
              const SizedBox(height: 3),
              Text(label, style: TextStyle(fontSize: 11, fontWeight: FontWeight.w700, color: selected ? p.accent : p.fg)),
            ]),
          ),
        ),
      ),
    );
  }
}

class _SpeakerPainter extends CustomPainter {
  _SpeakerPainter(this.p, this.selected);

  final RicePalette p;
  final bool selected;

  @override
  void paint(Canvas canvas, Size size) {
    final cabinet = Paint()..color = selected ? p.accent : p.box;
    final edge = Paint()
      ..color = p.accent
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.5;
    final detail = Paint()..color = selected ? p.bg : p.accent;
    final hole = Paint()..color = selected ? p.accent : p.box;
    final body = RRect.fromRectAndRadius(Rect.fromLTWH(1, 1, size.width - 2, size.height - 2), const Radius.circular(3));
    canvas.drawRRect(body, cabinet);
    canvas.drawRRect(body, edge);
    final cx = size.width / 2;
    // Tweeter: a small ring. Woofer: a ring with its dust cap.
    canvas.drawCircle(Offset(cx, 13), 5, detail);
    canvas.drawCircle(Offset(cx, 13), 2.5, hole);
    canvas.drawCircle(Offset(cx, 32), 11, detail);
    canvas.drawCircle(Offset(cx, 32), 8, hole);
    canvas.drawCircle(Offset(cx, 32), 3, detail);
  }

  @override
  bool shouldRepaint(_SpeakerPainter old) => old.selected != selected || old.p != p;
}

/// Distance rings around the listener: solid outside, dashed inside.
class _Rings extends CustomPainter {
  _Rings(this.color);

  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final paint = Paint()
      ..color = color
      ..style = PaintingStyle.stroke;
    final c = size.center(Offset.zero);
    canvas.drawCircle(c, 180, paint);
    for (final r in [120.0, 60.0]) {
      for (var a = 0.0; a < 2 * math.pi; a += 0.12) {
        canvas.drawArc(Rect.fromCircle(center: c, radius: r), a, 0.06, false, paint);
      }
    }
  }

  @override
  bool shouldRepaint(_Rings old) => old.color != color;
}

// ---- Games ---------------------------------------------------------------------------

/// Display name for a profile file: "Valorant_COM" -> Valorant, Competitive.
class ProfileName {
  const ProfileName(this.title, this.mode, this.base);

  final String title;
  final String? mode;
  final String base;

  static const _names = {
    'Razer THX device live': 'Same as Razer THX (live)',
    'Razer THX live': 'Razer per-app spatial (live)',
    'spotify': 'My THX settings',
    'APEX': 'Apex Legends',
    'ACValhalla': 'Assassin\'s Creed Valhalla',
    'ARK': 'Ark: Survival Evolved',
    'CSGO': 'Counter-Strike: Global Offensive',
    'RedDeadRedemption': 'Red Dead Redemption 2',
    'Cyberpunk2077': 'Cyberpunk 2077',
    'GTA5': 'GTA V',
    'PUBG': 'PUBG',
    'WOWSub': 'World of Warcraft',
    'bf2024': 'Battlefield 2042',
    'back4blood': 'Back 4 Blood',
    'yakuya': 'Yakuza: Like a Dragon',
    'TheOuterWorlds2': 'The Outer Worlds',
    'MetroExo': 'Metro Exodus',
    'HITMAN3': 'Hitman 3',
    'SGWContracts2': 'Sniper Ghost Warrior Contracts 2',
    'FlightSimulator': 'Microsoft Flight Simulator',
    'Rainbow6': 'Rainbow Six Siege',
    'HalfLife': 'Half-Life: Alyx',
    'DOOM': 'DOOM Eternal',
  };

  static ProfileName parse(String file) {
    String? mode;
    var base = file;
    if (file.endsWith('_COM')) {
      mode = 'Competitive';
      base = file.substring(0, file.length - 4);
    } else if (file.endsWith('_IMM')) {
      mode = 'Environmental';
      base = file.substring(0, file.length - 4);
    }
    var title = _names[base];
    if (title == null) {
      title = base.replaceAll('_', ' ').replaceAllMapped(RegExp(r'(?<=[a-z0-9])(?=[A-Z])'), (_) => ' ');
      if (title.isNotEmpty) title = title[0].toUpperCase() + title.substring(1);
    }
    return ProfileName(title, mode, base);
  }
}

/// Read-only list of the games THX has profiles for, and their modes.
class GamesPage extends StatelessWidget {
  const GamesPage({super.key, required this.engine});

  final EngineClient engine;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final games = <String, ({String title, bool com, bool imm})>{};
    for (final file in engine.status.profiles) {
      final n = ProfileName.parse(file);
      if (n.mode == null) continue;
      final g = games[n.base] ?? (title: n.title, com: false, imm: false);
      games[n.base] = (title: g.title, com: g.com || n.mode == 'Competitive', imm: g.imm || n.mode == 'Environmental');
    }
    final rows = games.values.toList()..sort((a, b) => a.title.toLowerCase().compareTo(b.title.toLowerCase()));
    Widget cell(bool yes) =>
        SizedBox(width: 160, child: Text(yes ? '✓ available' : '—', style: TextStyle(color: yes ? p.accent : p.muted)));
    return RiceBox(
      title: 'supported games',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        const Note("games with a thx profile. set a game's mode in apps once it has played."),
        const SizedBox(height: 8),
        Container(
          padding: const EdgeInsets.symmetric(vertical: 4),
          decoration: BoxDecoration(border: Border(bottom: BorderSide(color: p.line))),
          child: Row(children: [
            const Expanded(child: Note('game')),
            SizedBox(width: 160, child: Note('environmental')),
            SizedBox(width: 160, child: Note('competitive')),
          ]),
        ),
        for (final (i, g) in rows.indexed)
          DashedRow(last: i == rows.length - 1, children: [
            Expanded(child: Text(g.title.toLowerCase(), overflow: TextOverflow.ellipsis)),
            cell(g.imm),
            cell(g.com),
          ]),
        if (rows.isEmpty) const Padding(padding: EdgeInsets.symmetric(vertical: 6), child: Note('no game profiles found.')),
      ]),
    );
  }
}
