import 'dart:async';
import 'dart:io';
import 'dart:math' as math;

import 'package:flutter/material.dart';

import 'engine.dart';
import 'eq_profiles.dart';
import 'rice.dart';
import 'settings.dart';

void main() => runApp(const OpenThxApp());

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
  const OpenThxApp({super.key});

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
              scaffoldBackgroundColor: p.win,
              colorScheme: ColorScheme.dark(primary: p.accent, onPrimary: p.bg, surface: p.win, onSurface: p.fg, error: p.warn),
              textTheme: TextTheme(bodyMedium: TextStyle(color: p.fg, fontSize: 13)),
              textSelectionTheme: TextSelectionThemeData(cursorColor: p.accent, selectionColor: p.line),
              sliderTheme: SliderThemeData(
                trackHeight: 3,
                activeTrackColor: p.accent,
                inactiveTrackColor: p.line,
                thumbColor: p.accent,
                overlayColor: p.accent.withValues(alpha: 0.15),
                trackShape: const RectangularSliderTrackShape(),
                thumbShape: const _SquareThumb(),
                overlayShape: const RoundSliderOverlayShape(overlayRadius: 12),
                tickMarkShape: SliderTickMarkShape.noTickMark,
                showValueIndicator: ShowValueIndicator.never,
              ),
              scrollbarTheme: ScrollbarThemeData(thumbColor: WidgetStatePropertyAll(p.line), radius: Radius.zero),
            ),
            home: const Shell(),
          );
        },
      ),
    );
  }
}

/// Slider thumb as a small upright block, matching the square corners.
class _SquareThumb extends SliderComponentShape {
  const _SquareThumb();

  @override
  Size getPreferredSize(bool isEnabled, bool isDiscrete) => const Size(10, 18);

  @override
  void paint(PaintingContext context, Offset center,
      {required Animation<double> activationAnimation,
      required Animation<double> enableAnimation,
      required bool isDiscrete,
      required TextPainter labelPainter,
      required RenderBox parentBox,
      required SliderThemeData sliderTheme,
      required TextDirection textDirection,
      required double value,
      required double textScaleFactor,
      required Size sizeWithOverflow}) {
    context.canvas.drawRect(Rect.fromCenter(center: center, width: 10, height: 18), Paint()..color = sliderTheme.thumbColor!);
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

/// Small mode tag; crisp is filled, as in the preview.
class ModeTag extends StatelessWidget {
  const ModeTag(this.mode, {super.key});

  final String mode;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final filled = mode == 'crisp';
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 8),
      decoration: BoxDecoration(color: filled ? p.accent : null, border: Border.all(color: p.accent)),
      child: Text(mode, style: TextStyle(fontSize: 11, height: 1.6, color: filled ? p.bg : p.accent)),
    );
  }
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

// ---- Settings editor state shared by the EQ and speakers tabs ----------------------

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

// ---- Shell ---------------------------------------------------------------------------

enum Section { out, apps, eq, speakers, games }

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
  Section section = Section.out;

  @override
  void initState() {
    super.initState();
    engine.addListener(_onEngine);
    engine.start();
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
                  Section.out => OutPage(engine: engine, levels: levels, onChangeProfile: () => setState(() => section = Section.games)),
                  Section.apps => AppsPage(engine: engine),
                  Section.eq => EqPage(editor: editor),
                  Section.speakers => SpeakersPage(editor: editor),
                  Section.games => GamesPage(engine: engine),
                },
              ),
            ),
          ]),
        ),
      ),
    );
  }
}

String _listenLabel(String mode) => switch (mode) {
      'openthx' => 'openthx',
      'thx' => 'real thx',
      'bypass' => 'bypass',
      _ => 'not routed',
    };

class TopBar extends StatelessWidget {
  const TopBar({super.key, required this.engine, required this.selected, required this.onSelect});

  final EngineClient engine;
  final Section selected;
  final ValueChanged<Section> onSelect;

  static const labels = {
    Section.out: 'out',
    Section.apps: 'apps',
    Section.eq: 'eq',
    Section.speakers: 'speakers',
    Section.games: 'games',
  };

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final st = engine.status;
    Widget box(String text, {Color? color}) => Container(
          constraints: const BoxConstraints(minHeight: 30),
          padding: const EdgeInsets.symmetric(horizontal: 10),
          decoration: BoxDecoration(color: p.box, border: Border.all(color: color ?? p.line)),
          child: Center(
              widthFactor: 1,
              heightFactor: 1,
              child: Text(text, overflow: TextOverflow.ellipsis, style: TextStyle(fontSize: 12, color: color ?? p.fg))),
        );
    final status = switch (engine.connection) {
      EngineConnection.failed => box('engine off', color: p.warn),
      EngineConnection.starting => box('starting…'),
      EngineConnection.connected => box(_listenLabel(st.mode), color: st.mode == 'other' ? p.warn : null),
    };
    return Container(
      padding: const EdgeInsets.all(8),
      decoration: BoxDecoration(border: Border(bottom: BorderSide(color: p.line))),
      child: Row(children: [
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
        status,
        if (engine.connection == EngineConnection.connected && st.output.isNotEmpty) ...[
          const SizedBox(width: 6),
          ConstrainedBox(constraints: const BoxConstraints(maxWidth: 220), child: box(st.output.toLowerCase())),
        ],
      ]),
    );
  }
}

/// Two columns that stack on narrow windows.
class Columns extends StatelessWidget {
  const Columns({super.key, required this.left, required this.right, this.leftFlex = 1, this.rightFlex = 1});

  final Widget left;
  final Widget right;
  final int leftFlex;
  final int rightFlex;

  @override
  Widget build(BuildContext context) {
    return LayoutBuilder(builder: (context, box) {
      if (box.maxWidth < 820) return Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [left, const SizedBox(height: 6), right]);
      return Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
        Expanded(flex: leftFlex, child: left),
        const SizedBox(width: 14),
        Expanded(flex: rightFlex, child: right),
      ]);
    });
  }
}

Widget _stack(List<Widget> children) =>
    Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [for (final c in children) Padding(padding: const EdgeInsets.only(top: 6), child: c)]);

// ---- Out -----------------------------------------------------------------------------

class OutPage extends StatelessWidget {
  const OutPage({super.key, required this.engine, required this.levels, required this.onChangeProfile});

  final EngineClient engine;
  final LevelHistory levels;
  final VoidCallback onChangeProfile;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final st = engine.status;
    if (engine.connection == EngineConnection.failed) {
      return RiceBox(title: 'engine', child: Text((engine.error ?? 'unknown error').toLowerCase(), style: TextStyle(color: p.warn)));
    }
    final sounds = [
      ('openthx', 'openthx', 'apps play through openthx', true),
      // Comparing needs the real THX Spatial device, which only exists on Windows.
      if (Platform.isWindows) ('thx', 'real thx', st.thxAvailable ? 'compare with razer thx' : 'razer thx not found', st.thxAvailable),
      ('bypass', 'bypass', "no processing, as razer's spatial off", true),
    ];
    final listen = RiceBox(
      title: 'listen to',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        for (final (id, name, sub, enabled) in sounds)
          Padding(padding: const EdgeInsets.only(bottom: 6), child: _ListenRow(name: name, sub: sub, selected: st.mode == id, onPressed: enabled ? () => engine.setMode(id) : null)),
        Note(switch (st.mode) {
          // Linux: the engine's null sink "openTHX" takes the cable's place.
          'bypass' when Platform.isLinux => "default output: openthx. spatial off, as razer's spatial off.",
          'openthx' when Platform.isLinux => 'default output: openthx. apps go through openthx.',
          _ when Platform.isLinux => 'default output is "${st.defaultOutput}", so openthx is not processing. pick one above.',
          'thx' => 'windows output: speakers (thx spatial). apps go through real thx.',
          'bypass' => "windows output: cable input. spatial off, as razer's spatial off.",
          'openthx' => 'windows output: cable input. apps go through openthx.',
          _ => 'windows output is "${st.defaultOutput}", so neither openthx nor thx is processing. pick one above.',
        }, color: st.mode == 'other' ? p.warn : null),
      ]),
    );

    final app = st.appName.isNotEmpty ? st.appName.toLowerCase() : 'apps';
    final via = Platform.isLinux ? 'pipewire' : 'cable';
    final path = switch (st.mode) {
      'thx' => '$app › thx spatial › ${st.output.toLowerCase()}',
      'bypass' => '$app › $via › ${st.output.toLowerCase()}',
      _ => '$app › $via › ${Platform.isLinux ? 'wine:thx' : 'openthx'} › ${st.output.toLowerCase()}',
    };
    final output = RiceBox(
      title: 'output',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Text(path, style: const TextStyle(fontSize: 13)),
        const SizedBox(height: 4),
        Note('${st.underruns} underruns'),
        const SizedBox(height: 10),
        Container(
          height: 34,
          padding: const EdgeInsets.symmetric(horizontal: 10),
          decoration: BoxDecoration(border: Border.all(color: p.line)),
          child: DropdownButtonHideUnderline(
            child: DropdownButton<String>(
              value: st.outputs.contains(st.output) ? st.output : null,
              hint: Text(st.output.isEmpty ? 'pick your headphones' : st.output.toLowerCase(), style: TextStyle(color: p.muted, fontSize: 13)),
              isExpanded: true,
              iconEnabledColor: p.accent,
              style: TextStyle(fontSize: 13, color: p.fg, fontFamily: _fontFamily, fontFamilyFallback: _fontFallback),
              dropdownColor: p.win,
              borderRadius: BorderRadius.zero,
              items: [for (final o in st.outputs) DropdownMenuItem(value: o, child: Text(o.toLowerCase(), overflow: TextOverflow.ellipsis))],
              onChanged: (o) {
                if (o != null && o != st.output) engine.setOutput(o);
              },
            ),
          ),
        ),
        if (Platform.isWindows && st.cableChannels > 0 && st.cableChannels < 8) ...[
          const SizedBox(height: 10),
          Note('the cable is set to ${st.cableChannels} channels, so games send openthx stereo instead of 7.1.', color: p.warn),
          const SizedBox(height: 6),
          Align(alignment: Alignment.centerLeft, child: RiceButton(label: 'set up 7.1', onPressed: () => engine.setUpCable71())),
        ],
        const SizedBox(height: 12),
        Note(Platform.isWindows
            ? "switching changes windows' output device, like the sound flyout does."
            : 'switching changes the default output, like the sound settings do.'),
        const SizedBox(height: 10),
        Align(alignment: Alignment.centerLeft, child: StartWithWindows(engine: engine)),
        if (Platform.isWindows) ...[const SizedBox(height: 12), RestartThxButton(engine: engine)],
      ]),
    );

    final silent = st.hpRmsDb < -90;
    final ears = RiceBox(
      title: 'at your ears',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Row(crossAxisAlignment: CrossAxisAlignment.baseline, textBaseline: TextBaseline.alphabetic, children: [
          Text(silent ? '—' : st.atEarsDb.toStringAsFixed(1), style: TextStyle(fontSize: 40, fontWeight: FontWeight.w700, color: p.accent)),
          const SizedBox(width: 10),
          Note('db re full scale'),
        ]),
        Note('signal ${silent ? '—' : '${st.hpRmsDb.toStringAsFixed(1)} dbfs'} (3 s avg) + '
            'headphone volume ${(st.hpVolume * 100).round()}% (${st.hpVolumeDb.toStringAsFixed(1)} db)'),
        const SizedBox(height: 10),
        SizedBox(height: 110, child: CustomPaint(painter: CavaBars(levels.db, p.accent, p.warn))),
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
          Note('switch openthx / real thx and compare this number. 1 db louder already sounds "better".'),
        ],
      ]),
    );

    final profile = ProfileName.parse(st.profile);
    final playing = st.apps.where((a) => a.active).toList();
    final now = RiceBox(
      title: 'playing',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        for (final a in playing)
          DashedRow(children: [
            Expanded(child: Text(_appName(a), overflow: TextOverflow.ellipsis)),
            ModeTag(modeLabel(a.mode)),
          ]),
        if (playing.isEmpty) const Padding(padding: EdgeInsets.symmetric(vertical: 6), child: Note('nothing playing through openthx.')),
        DashedRow(last: true, children: [
          Text('profile ', style: TextStyle(color: p.muted)),
          Expanded(child: Text(profile.title.toLowerCase(), overflow: TextOverflow.ellipsis)),
          if (profile.mode != null) ...[ModeTag(modeLabel(profile.mode == 'Competitive' ? 'COM' : 'IMM')), const SizedBox(width: 8)],
          RiceButton(label: 'change ›', onPressed: onChangeProfile),
        ]),
      ]),
    );

    return Columns(left: _stack([listen, output]), right: _stack([ears, now]));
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
              Text('  $sub', style: TextStyle(fontSize: 11, color: fg.withValues(alpha: 0.75))),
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
            decoration: BoxDecoration(border: Border.all(color: p.line)),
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

// ---- EQ ------------------------------------------------------------------------------

class EqPage extends StatelessWidget {
  const EqPage({super.key, required this.editor});

  final SettingsEditor editor;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final s = editor.settings;
    if (s == null) return const RiceBox(title: 'global eq', child: Note('loading settings…'));
    final gains = s.eq;
    final store = editor.profiles;
    final current = store.current;
    final profiles = RiceBox(
      title: 'profiles',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Wrap(spacing: 6, runSpacing: 6, children: [
          for (var i = 0; i < store.profiles.length; i++)
            RiceButton(
              label: store.profiles[i].name.toLowerCase(),
              selected: i == store.selected,
              semanticLabel: '${store.profiles[i].name} EQ profile${i == store.selected ? ', selected' : ''}',
              onPressed: () => editor.selectProfile(i),
            ),
        ]),
        const SizedBox(height: 10),
        Wrap(spacing: 6, runSpacing: 6, children: [
          RiceButton(label: 'new', quiet: true, semanticLabel: 'New custom EQ profile', onPressed: editor.addProfile),
          RiceButton(
            label: 'rename',
            quiet: true,
            onPressed: current.builtIn
                ? null
                : () async {
                    final name = await showDialog<String>(context: context, builder: (_) => RenameDialog(initial: current.name));
                    if (name != null) editor.renameProfile(name);
                  },
          ),
          RiceButton(
            label: 'delete',
            quiet: true,
            onPressed: current.builtIn
                ? null
                : () async {
                    final ok = await showDialog<bool>(context: context, builder: (_) => DeleteDialog(name: current.name));
                    if (ok == true) editor.deleteProfile();
                  },
          ),
          RiceButton(label: '↑', quiet: true, semanticLabel: 'Move up', onPressed: store.selected == 0 ? null : () => editor.moveProfile(-1)),
          RiceButton(
            label: '↓',
            quiet: true,
            semanticLabel: 'Move down',
            onPressed: store.selected == store.profiles.length - 1 ? null : () => editor.moveProfile(1),
          ),
        ]),
      ]),
    );
    final bands = RiceBox(
      title: 'global eq · ${current.name.toLowerCase()}',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        SizedBox(height: 70, width: double.infinity, child: CustomPaint(painter: EqCurve(gains, p.accent, p.line))),
        const SizedBox(height: 6),
        for (var i = 0; i < 10; i++)
          Row(children: [
            SizedBox(width: 64, child: Text('${bandLabels[i]} hz', style: TextStyle(fontSize: 12, color: p.muted))),
            Expanded(
              child: SizedBox(
                height: 28,
                child: Slider(
                  value: gains[i].clamp(-12, 12).toDouble(),
                  min: -12,
                  max: 12,
                  divisions: 24,
                  semanticFormatterCallback: (v) => '${bandLabels[i]} Hz ${v.round()} dB',
                  onChanged: (v) {
                    if (v.round() != gains[i].round()) editor.setBand(i, v.round());
                  },
                ),
              ),
            ),
            SizedBox(
              width: 56,
              child: Text('${gains[i] > 0 ? '+' : ''}${gains[i].round()} db', textAlign: TextAlign.right, style: const TextStyle(fontSize: 12)),
            ),
          ]),
      ]),
    );
    final effects = RiceBox(
      title: 'effects',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        for (final (i, (effect, label)) in const [
          (Effect.bass, 'bass boost'),
          (Effect.normalization, 'sound normalization'),
          (Effect.vocal, 'vocal clarity'),
        ].indexed)
          EffectRow(editor: editor, effect: effect, label: label, last: i == 2),
      ]),
    );
    return Columns(left: _stack([profiles, bands]), right: _stack([effects]), leftFlex: 3, rightFlex: 2);
  }
}

class EqCurve extends CustomPainter {
  EqCurve(this.gains, this.color, this.grid);

  final List<double> gains;
  final Color color;
  final Color grid;

  @override
  void paint(Canvas canvas, Size size) {
    final mid = size.height / 2;
    final dash = Paint()
      ..color = grid
      ..strokeWidth = 1;
    for (var x = 0.0; x < size.width; x += 8) {
      canvas.drawLine(Offset(x, mid), Offset(x + 4, mid), dash);
    }
    final path = Path();
    for (var i = 0; i < gains.length; i++) {
      final x = size.width * (i + 0.5) / gains.length;
      final y = mid - gains[i] / 12 * (mid - 4);
      i == 0 ? path.moveTo(x, y) : path.lineTo(x, y);
    }
    canvas.drawPath(
        path,
        Paint()
          ..color = color
          ..strokeWidth = 2
          ..style = PaintingStyle.stroke);
  }

  @override
  bool shouldRepaint(EqCurve old) => old.gains.toString() != gains.toString() || old.color != color || old.grid != grid;
}

class EffectRow extends StatelessWidget {
  const EffectRow({super.key, required this.editor, required this.effect, required this.label, this.last = false});

  final SettingsEditor editor;
  final Effect effect;
  final String label;
  final bool last;

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final s = editor.settings!;
    final on = s.effectOn(effect);
    final level = (s.effectLevel(effect) * 100).round().clamp(EffectValue.min, EffectValue.max);
    return CustomPaint(
      painter: last ? null : _DashedRule(p.line),
      child: Padding(
        padding: const EdgeInsets.fromLTRB(0, 6, 0, 10),
        child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
          Row(children: [
            Expanded(child: Text(label)),
            RiceButton(label: on ? 'on' : 'off', selected: on, semanticLabel: label, onPressed: () => editor.setEffect(effect, on: !on)),
          ]),
          // Razer's knob: whole numbers 10..100; off is the switch above.
          SizedBox(
            height: 28,
            child: Slider(
              value: level.toDouble(),
              min: EffectValue.min.toDouble(),
              max: EffectValue.max.toDouble(),
              divisions: EffectValue.max - EffectValue.min,
              semanticFormatterCallback: (v) => '$label ${v.round()}',
              onChanged: (v) {
                if (v.round() != level) editor.setEffect(effect, value: v.round());
              },
            ),
          ),
          Note('$level'),
        ]),
      ),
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

// ---- Speakers (calibration) ----------------------------------------------------------

class SpeakersPage extends StatefulWidget {
  const SpeakersPage({super.key, required this.editor});

  final SettingsEditor editor;

  @override
  State<SpeakersPage> createState() => _SpeakersPageState();
}

class _SpeakersPageState extends State<SpeakersPage> {
  int selected = 0;

  static const names = Calibration.names;
  static const short = Calibration.short;

  Widget _slider(String label, String value, Slider slider) => Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Padding(
          padding: const EdgeInsets.only(top: 6),
          child: Row(children: [Expanded(child: Text(label)), Text(value)]),
        ),
        SizedBox(height: 28, child: slider),
      ]);

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final editor = widget.editor;
    final s = editor.settings;
    if (s == null) return const RiceBox(title: 'speakers', child: Note('loading settings…'));
    final speakers = s.speakers;
    if (speakers.isEmpty) return const RiceBox(title: 'speakers', child: Note('this profile has no speaker layout.'));
    final sel = speakers[selected.clamp(0, speakers.length - 1)];
    final name = names[sel.channel.clamp(0, 7)];
    final distance = ((speakers.first.range) * 100).clamp(0, 100).toDouble();
    final testing = editor.engine.status.testChannel >= 0;
    final field = RiceBox(
      title: 'speakers',
      child: Center(
        child: SizedBox(
          width: 340,
          height: 340,
          child: Stack(children: [
            Positioned.fill(child: CustomPaint(painter: _Rings(p.line))),
            Positioned(
              left: 140,
              top: 140,
              child: Container(
                width: 60,
                height: 60,
                alignment: Alignment.center,
                decoration: BoxDecoration(shape: BoxShape.circle, border: Border.all(color: p.accent, width: 2)),
                child: Note('you'),
              ),
            ),
            for (final sp in speakers)
              if (sp.channel != 3) // the subwoofer has no position
                _speaker(sp, sp.channel == sel.channel),
          ]),
        ),
      ),
    );
    final controls = RiceBox(
      title: name.toLowerCase(),
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        _slider(
          'volume',
          '${sel.gainDb > 0 ? '+' : ''}${sel.gainDb.round()} db',
          Slider(
            value: sel.gainDb.clamp(Calibration.minGainDb, Calibration.maxGainDb).toDouble(),
            min: Calibration.minGainDb,
            max: Calibration.maxGainDb,
            divisions: 18,
            semanticFormatterCallback: (v) => '$name volume ${v.round()} dB',
            onChanged: (v) => editor.edit((x) => x.setSpeakerGain(sel.channel, v.roundToDouble())),
          ),
        ),
        if (sel.channel != 3) ...[
          Builder(builder: (context) {
            final (lo, hi) = Calibration.sectors[sel.channel.clamp(0, 7)];
            return _slider(
              'angle',
              '${sel.azimuth.round()}°',
              Slider(
                value: sel.azimuth.clamp(lo, hi).toDouble(),
                min: lo,
                max: hi,
                divisions: (hi - lo).round(),
                semanticFormatterCallback: (v) => '$name angle ${v.round()} degrees',
                onChanged: (v) => editor.edit((x) => x.setSpeakerAzimuth(sel.channel, v.roundToDouble())),
              ),
            );
          }),
          _slider(
            'speaker distance',
            '${(sel.range * 100).round()}',
            Slider(
              value: (sel.range * 100).clamp(0, 100).toDouble(),
              min: 0,
              max: 100,
              divisions: 100,
              semanticFormatterCallback: (v) => '$name distance ${v.round()}',
              onChanged: (v) => editor.edit((x) => x.setSpeakerRange(sel.channel, v.roundToDouble() / 100)),
            ),
          ),
        ],
      ]),
    );
    final all = RiceBox(
      title: 'all speakers',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        _slider(
          'distance',
          '${distance.round()}',
          Slider(
            value: distance,
            min: 0,
            max: 100,
            divisions: 100,
            semanticFormatterCallback: (v) => 'Distance ${v.round()}',
            onChanged: (v) => editor.edit((x) => x.setDistance(v.roundToDouble() / 100)),
          ),
        ),
        const SizedBox(height: 10),
        Wrap(spacing: 6, runSpacing: 6, children: [
          RiceButton(
            label: testing ? 'stop' : 'test sound',
            selected: true,
            semanticLabel: 'Play a test sound on every speaker',
            onPressed: () => testing ? editor.engine.stopTest() : editor.engine.testSpeakers(),
          ),
          RiceButton(
            label: 'reset',
            semanticLabel: 'Reset calibration to defaults',
            onPressed: () => editor.edit((x) => x.resetCalibration()),
          ),
        ]),
        const SizedBox(height: 10),
        const Note('place the virtual speakers where you hear them. picking a speaker plays its test sound, as razer does.'),
      ]),
    );
    return Columns(left: _stack([field]), right: _stack([controls, all]));
  }

  Widget _speaker(Speaker sp, bool isSelected) {
    final r = 40 + (sp.range * 100).clamp(0, 100) * 1.2;
    final a = sp.azimuth * math.pi / 180;
    final x = 170 + r * math.sin(a), y = 170 - r * math.cos(a);
    return Positioned(
      left: x - 22,
      top: y - 22,
      child: RiceButton(
        label: short[sp.channel.clamp(0, 7)].toLowerCase(),
        selected: isSelected,
        size: const Size(44, 44),
        semanticLabel: '${names[sp.channel.clamp(0, 7)]} speaker',
        // As in Razer's map: picking a speaker also plays its test sound.
        onPressed: () {
          setState(() => selected = sp.channel);
          widget.editor.engine.testSpeakers(sp.channel);
        },
      ),
    );
  }
}

/// Dashed distance rings around the listener.
class _Rings extends CustomPainter {
  _Rings(this.color);

  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final paint = Paint()
      ..color = color
      ..style = PaintingStyle.stroke;
    final c = size.center(Offset.zero);
    for (final r in [150.0, 75.0]) {
      for (var a = 0.0; a < 2 * math.pi; a += 0.12) {
        canvas.drawArc(Rect.fromCircle(center: c, radius: r), a, 0.06, false, paint);
      }
    }
  }

  @override
  bool shouldRepaint(_Rings old) => old.color != color;
}

// ---- Game profiles -------------------------------------------------------------------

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

class GamesPage extends StatefulWidget {
  const GamesPage({super.key, required this.engine});

  final EngineClient engine;

  @override
  State<GamesPage> createState() => _GamesPageState();
}

class _GamesPageState extends State<GamesPage> {
  String query = '';

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final st = widget.engine.status;
    // Group COM/IMM files per game.
    final games = <String, ({String title, String? com, String? imm})>{};
    final own = <String>[];
    for (final file in st.profiles) {
      final n = ProfileName.parse(file);
      if (n.mode == null) {
        own.add(file);
        continue;
      }
      final g = games[n.base] ?? (title: n.title, com: null, imm: null);
      games[n.base] = n.mode == 'Competitive' ? (title: g.title, com: file, imm: g.imm) : (title: g.title, com: g.com, imm: file);
    }
    final rows = games.values.where((g) => query.isEmpty || g.title.toLowerCase().contains(query.toLowerCase())).toList()
      ..sort((a, b) => a.title.toLowerCase().compareTo(b.title.toLowerCase()));

    Widget chip(String? file, String label) {
      if (file == null) return const SizedBox.shrink();
      final active = file == st.profile;
      return RiceButton(
        label: label,
        selected: active,
        semanticLabel: '${ProfileName.parse(file).title} $label',
        onPressed: active ? () {} : () => widget.engine.setProfile(file),
      );
    }

    return _stack([
      RiceBox(
        title: 'my profiles',
        child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
          for (final (i, file) in own.indexed)
            DashedRow(last: i == own.length - 1, children: [
              Expanded(
                  child: Text(ProfileName.parse(file).title.toLowerCase(),
                      style: TextStyle(color: file == st.profile ? p.accent : p.fg, fontWeight: file == st.profile ? FontWeight.w700 : FontWeight.w400))),
              RiceButton(label: file == st.profile ? 'active' : 'use', selected: file == st.profile, onPressed: () => widget.engine.setProfile(file)),
            ]),
          if (own.isEmpty) const Note('none.'),
        ]),
      ),
      RiceBox(
        title: 'game profiles',
        child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
          TextField(
            onChanged: (v) => setState(() => query = v),
            style: const TextStyle(fontSize: 13),
            decoration: _fieldDecoration(p, hint: 'search games'),
          ),
          const SizedBox(height: 6),
          for (final (i, g) in rows.indexed)
            DashedRow(last: i == rows.length - 1, children: [
              Expanded(
                child: Text(g.title.toLowerCase(),
                    style: TextStyle(color: st.profile == g.com || st.profile == g.imm ? p.accent : p.fg)),
              ),
              chip(g.com, 'competitive'),
              const SizedBox(width: 6),
              chip(g.imm, 'environmental'),
            ]),
          if (rows.isEmpty) const Padding(padding: EdgeInsets.symmetric(vertical: 6), child: Note('no games match.')),
        ]),
      ),
    ]);
  }
}

// ---- Per-app sound modes ----------------------------------------------------------

String _appName(AppMode a) => (a.game.isNotEmpty ? a.game : (a.title.isNotEmpty ? a.title : a.name)).toLowerCase();

/// Short lowercase label of an app mode.
String modeLabel(String mode) => switch (mode) {
      'IMM' => 'env',
      'COM' => 'comp',
      _ => mode.toLowerCase(),
    };

/// Razer-style app list: stereo, THX Spatial or crisp for every app, plus the
/// game's own THX modes for games Razer recognises by executable name.
class AppsPage extends StatelessWidget {
  const AppsPage({super.key, required this.engine});

  final EngineClient engine;

  static const _order = ['stereo', 'spatial', 'crisp', 'IMM', 'COM'];

  @override
  Widget build(BuildContext context) {
    final p = Rice.of(context);
    final st = engine.status;
    return RiceBox(
      title: 'apps',
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Row(children: [
          const Expanded(child: Note('each app plays in its own mode. games in thx\'s list also get their game profile.')),
          const SizedBox(width: 10),
          RiceButton(label: 'import from razer thx', quiet: true, onPressed: engine.importRazer),
        ]),
        const SizedBox(height: 4),
        const Note('stereo: no thx · spatial: 8 virtual speakers · crisp: spatial, no room · env / comp: the game\'s thx profile'),
        const SizedBox(height: 6),
        for (final (i, a) in st.apps.indexed)
          DashedRow(last: i == st.apps.length - 1, children: [
            SizedBox(
              width: 200,
              child: Text(_appName(a),
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(color: a.active ? p.accent : p.fg, fontWeight: a.active ? FontWeight.w700 : FontWeight.w400)),
            ),
            SizedBox(width: 70, child: Note(a.active ? 'playing' : 'idle')),
            Expanded(
              child: Wrap(spacing: 6, runSpacing: 6, children: [
                for (final m in _order.where(a.modes.contains))
                  RiceButton(
                    label: modeLabel(m),
                    selected: a.mode == m,
                    semanticLabel: '${_appName(a)} ${modeLabel(m)}',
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
          ]),
        if (st.apps.isEmpty) const Padding(padding: EdgeInsets.symmetric(vertical: 6), child: Note('no apps yet. play something through openthx.')),
      ]),
    );
  }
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
      label: '${Platform.isLinux ? 'starts at login' : 'starts with windows'}: ${on == true ? 'on' : 'off'}',
      selected: on == true,
      semanticLabel: Platform.isLinux ? 'Start openTHX at login' : 'Start openTHX with Windows',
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
