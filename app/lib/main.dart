import 'dart:async';
import 'dart:io';
import 'dart:math' as math;

import 'package:flutter/material.dart';

import 'engine.dart';
import 'eq_profiles.dart';
import 'settings.dart';

void main() => runApp(const OpenThxApp());

// ---- Neo-brutalist look (from the design canvas) -----------------------------------

abstract final class Palette {
  static const paper = Color(0xFFF6F1E7);
  static const white = Color(0xFFFFFFFF);
  static const ink = Color(0xFF111111);
  static const yellow = Color(0xFFFFD23F);
  static const blue = Color(0xFF3D5AFE);
  static const pink = Color(0xFFFF5C8A);
  static const mint = Color(0xFFB8F2D0);
  static const lavender = Color(0xFFC9D3FF);
  static const rose = Color(0xFFFFC7D8);
  static const cream = Color(0xFFFFF7D1);
  static const disabled = Color(0xFFE6E6E6);
}

const _border = BorderSide(color: Palette.ink, width: 3);
const _mono = TextStyle(fontFamily: 'Consolas', fontWeight: FontWeight.w700, fontFeatures: [FontFeature.tabularFigures()]);

BoxDecoration block({Color color = Palette.white, double shadow = 6}) => BoxDecoration(
      color: color,
      border: const Border.fromBorderSide(_border),
      boxShadow: shadow > 0 ? [BoxShadow(color: Palette.ink, offset: Offset(shadow, shadow))] : null,
    );

class OpenThxApp extends StatelessWidget {
  const OpenThxApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'openTHX',
      debugShowCheckedModeBanner: false,
      theme: ThemeData(
        brightness: Brightness.light,
        scaffoldBackgroundColor: Palette.paper,
        colorScheme: const ColorScheme.light(primary: Palette.ink, surface: Palette.white),
        textTheme: const TextTheme(bodyMedium: TextStyle(color: Palette.ink, fontSize: 15)),
        sliderTheme: const SliderThemeData(
          trackHeight: 6,
          activeTrackColor: Palette.ink,
          inactiveTrackColor: Palette.white,
          thumbColor: Palette.yellow,
          overlayColor: Color(0x22111111),
          thumbShape: RoundSliderThumbShape(enabledThumbRadius: 10, elevation: 0),
        ),
      ),
      home: const Shell(),
    );
  }
}

class BrutalCard extends StatelessWidget {
  const BrutalCard({super.key, required this.child, this.color = Palette.white, this.padding = const EdgeInsets.all(20)});

  final Widget child;
  final Color color;
  final EdgeInsets padding;

  @override
  Widget build(BuildContext context) => Container(padding: padding, decoration: block(color: color), child: child);
}

class CardTitle extends StatelessWidget {
  const CardTitle(this.text, {super.key});

  final String text;

  @override
  Widget build(BuildContext context) =>
      Text(text.toUpperCase(), style: const TextStyle(fontSize: 20, fontWeight: FontWeight.w900, letterSpacing: 0.3));
}

/// Button with a hard shadow; selected buttons sit "pressed" without it.
class BrutalButton extends StatelessWidget {
  const BrutalButton({
    super.key,
    required this.label,
    required this.onPressed,
    this.color = Palette.white,
    this.selected = false,
    this.size,
    this.semanticLabel,
  });

  final String label;
  final VoidCallback? onPressed;
  final Color color;
  final bool selected;
  final Size? size;
  final String? semanticLabel;

  @override
  Widget build(BuildContext context) {
    final enabled = onPressed != null;
    final fill = !enabled ? Palette.disabled : (selected ? Palette.ink : color);
    final textColor = !enabled ? const Color(0xFF666666) : (fill == Palette.ink || fill == Palette.blue ? Palette.white : Palette.ink);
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
            constraints: const BoxConstraints(minHeight: 44, minWidth: 44),
            padding: size == null ? const EdgeInsets.symmetric(horizontal: 16, vertical: 12) : EdgeInsets.zero,
            alignment: Alignment.center,
            decoration: block(color: fill, shadow: selected || !enabled ? 0 : 4),
            transform: selected ? Matrix4.translationValues(4, 4, 0) : null,
            child: Text(label, textAlign: TextAlign.center, style: TextStyle(fontSize: 14, fontWeight: FontWeight.w800, color: textColor)),
          ),
        ),
      ),
    );
  }
}

class ModeTag extends StatelessWidget {
  const ModeTag(this.mode, {super.key, this.dim = false});

  final String mode;
  final bool dim;

  @override
  Widget build(BuildContext context) {
    final competitive = mode == 'Competitive';
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
      decoration: BoxDecoration(
        color: dim ? Palette.white : (competitive ? Palette.lavender : Palette.rose),
        border: Border.all(color: Palette.ink, width: 2),
      ),
      child: Text(mode.toUpperCase(), style: const TextStyle(fontSize: 12, fontWeight: FontWeight.w800)),
    );
  }
}

// ---- Settings editor state shared by the EQ and calibration tabs -------------------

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

// ---- Shell ---------------------------------------------------------------------------

enum Section { audio, apps, eq, calibration, games }

class Shell extends StatefulWidget {
  const Shell({super.key});

  @override
  State<Shell> createState() => _ShellState();
}

class _ShellState extends State<Shell> {
  final engine = EngineClient();
  late final editor = SettingsEditor(engine);
  Section section = Section.audio;

  @override
  void initState() {
    super.initState();
    engine.start();
  }

  @override
  void dispose() {
    editor.dispose();
    engine.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      body: ListenableBuilder(
        listenable: Listenable.merge([engine, editor]),
        builder: (context, _) => SingleChildScrollView(
          padding: const EdgeInsets.fromLTRB(20, 24, 30, 32),
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 1200),
              child: Container(
                decoration: block(shadow: 10),
                child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
                  Header(engine: engine),
                  Tabs(selected: section, onSelect: (s) => setState(() => section = s)),
                  Padding(
                    padding: const EdgeInsets.fromLTRB(20, 24, 26, 32),
                    child: switch (section) {
                      Section.audio => AudioPage(engine: engine, onChangeProfile: () => setState(() => section = Section.games)),
                      Section.apps => AppsPage(engine: engine),
                      Section.eq => EqPage(editor: editor),
                      Section.calibration => CalibrationPage(editor: editor),
                      Section.games => GamesPage(engine: engine),
                    },
                  ),
                ]),
              ),
            ),
          ),
        ),
      ),
    );
  }
}

class Header extends StatelessWidget {
  const Header({super.key, required this.engine});

  final EngineClient engine;

  @override
  Widget build(BuildContext context) {
    final on = engine.status.mode != 'bypass';
    final connected = engine.connection == EngineConnection.connected;
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 20, vertical: 16),
      decoration: const BoxDecoration(color: Palette.yellow, border: Border(bottom: _border)),
      child: Wrap(
        alignment: WrapAlignment.spaceBetween,
        crossAxisAlignment: WrapCrossAlignment.center,
        spacing: 16,
        runSpacing: 12,
        children: [
          Row(mainAxisSize: MainAxisSize.min, children: [
            Container(
              width: 36,
              height: 36,
              color: Palette.ink,
              alignment: Alignment.center,
              child: Container(
                width: 18,
                height: 18,
                decoration: BoxDecoration(shape: BoxShape.circle, border: Border.all(color: Palette.yellow, width: 3)),
              ),
            ),
            const SizedBox(width: 12),
            const Text('OPENTHX', style: TextStyle(fontSize: 22, fontWeight: FontWeight.w900, letterSpacing: 0.5)),
          ]),
          if (!connected)
            Container(
              padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 12),
              decoration: block(color: engine.connection == EngineConnection.failed ? Palette.pink : Palette.white, shadow: 4),
              child: Text(engine.connection == EngineConnection.failed ? 'ENGINE OFF' : 'STARTING…',
                  style: const TextStyle(fontWeight: FontWeight.w800)),
            )
          else
            BrutalButton(
              label: on ? 'SPATIAL ON' : 'SPATIAL OFF',
              color: on ? Palette.ink : Palette.white,
              selected: false,
              semanticLabel: 'Spatial audio',
              onPressed: () => engine.setMode(on ? 'bypass' : 'openthx'),
            ),
        ],
      ),
    );
  }
}

class Tabs extends StatelessWidget {
  const Tabs({super.key, required this.selected, required this.onSelect});

  final Section selected;
  final ValueChanged<Section> onSelect;

  static const labels = {
    Section.audio: 'AUDIO',
    Section.apps: 'APPS',
    Section.eq: 'EQ',
    Section.calibration: 'CALIBRATION',
    Section.games: 'GAME PROFILES',
  };

  @override
  Widget build(BuildContext context) {
    return Container(
      decoration: const BoxDecoration(border: Border(bottom: _border)),
      child: Wrap(children: [
        for (final s in Section.values)
          Material(
            color: s == selected ? Palette.ink : Palette.white,
            child: InkWell(
              onTap: () => onSelect(s),
              child: Container(
                height: 52,
                padding: const EdgeInsets.symmetric(horizontal: 22),
                decoration: const BoxDecoration(border: Border(right: _border)),
                child: Center(
                  widthFactor: 1,
                  child: Text(labels[s]!,
                      style: TextStyle(fontSize: 15, fontWeight: FontWeight.w800, color: s == selected ? Palette.yellow : Palette.ink)),
                ),
              ),
            ),
          ),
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
      if (box.maxWidth < 820) return Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [left, const SizedBox(height: 24), right]);
      return Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
        Expanded(flex: leftFlex, child: left),
        const SizedBox(width: 24),
        Expanded(flex: rightFlex, child: right),
      ]);
    });
  }
}

// ---- Audio ---------------------------------------------------------------------------

class AudioPage extends StatelessWidget {
  const AudioPage({super.key, required this.engine, required this.onChangeProfile});

  final EngineClient engine;
  final VoidCallback onChangeProfile;

  @override
  Widget build(BuildContext context) {
    final st = engine.status;
    if (engine.connection == EngineConnection.failed) {
      return BrutalCard(
        color: Palette.rose,
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          const CardTitle('Engine not running'),
          const SizedBox(height: 10),
          Text(engine.error ?? 'Unknown error'),
        ]),
      );
    }
    final profile = ProfileName.parse(st.profile);
    final sounds = [
      ('openthx', 'OPENTHX', Palette.mint, true),
      // Comparing needs the real THX Spatial device, which only exists on Windows.
      if (Platform.isWindows) ('thx', 'REAL THX', Palette.lavender, st.thxAvailable),
      ('bypass', 'STEREO', Palette.white, true),
    ];
    final output = BrutalCard(
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        const CardTitle('Output'),
        const SizedBox(height: 14),
        const Text('Headphones', style: TextStyle(fontSize: 14, fontWeight: FontWeight.w800)),
        const SizedBox(height: 6),
        Container(
          width: double.infinity,
          height: 48,
          padding: const EdgeInsets.symmetric(horizontal: 12),
          decoration: block(shadow: 0),
          child: DropdownButtonHideUnderline(
            child: DropdownButton<String>(
              value: st.outputs.contains(st.output) ? st.output : null,
              hint: Text(st.output.isEmpty ? 'Pick your headphones' : st.output),
              isExpanded: true,
              style: const TextStyle(fontSize: 15, color: Palette.ink),
              dropdownColor: Palette.white,
              items: [for (final o in st.outputs) DropdownMenuItem(value: o, child: Text(o, overflow: TextOverflow.ellipsis))],
              onChanged: (o) {
                if (o != null && o != st.output) engine.setOutput(o);
              },
            ),
          ),
        ),
        if (Platform.isWindows && st.cableChannels > 0 && st.cableChannels < 8) ...[
          const SizedBox(height: 12),
          Container(
            padding: const EdgeInsets.all(12),
            decoration: block(color: Palette.rose, shadow: 0),
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Text('The cable is set to ${st.cableChannels} channels, so games send openTHX stereo instead of 7.1.',
                  style: const TextStyle(fontWeight: FontWeight.w700)),
              const SizedBox(height: 10),
              BrutalButton(label: 'SET UP 7.1', color: Palette.yellow, onPressed: () => engine.setUpCable71()),
            ]),
          ),
        ],
        const SizedBox(height: 18),
        const Text('Modes', style: TextStyle(fontSize: 14, fontWeight: FontWeight.w800)),
        const SizedBox(height: 8),
        const _ModeLegend(),
        const SizedBox(height: 18),
        const Text('Listen to', style: TextStyle(fontSize: 14, fontWeight: FontWeight.w800)),
        const SizedBox(height: 10),
        Wrap(spacing: 12, runSpacing: 12, children: [
          for (final (id, label, color, enabled) in sounds)
            BrutalButton(label: label, color: color, selected: st.mode == id, onPressed: enabled ? () => engine.setMode(id) : null),
        ]),
        const SizedBox(height: 12),
        Text(switch (st.mode) {
          // Linux: the engine's null sink "openTHX" takes the cable's place.
          'bypass' when Platform.isLinux => "Default output: openTHX. Spatial off, as Razer's SPATIAL OFF.",
          'openthx' when Platform.isLinux => 'Default output: openTHX. Apps go through openTHX.',
          _ when Platform.isLinux => 'Default output is "${st.defaultOutput}", so openTHX is not processing. Pick one above.',
          'thx' => 'Windows output: Speakers (THX Spatial). Apps go through real THX.',
          'bypass' => "Windows output: CABLE Input. Spatial off, as Razer's SPATIAL OFF.",
          'openthx' => 'Windows output: CABLE Input. Apps go through openTHX.',
          _ => 'Windows output is "${st.defaultOutput}", so neither openTHX nor THX is processing. Pick one above.',
        }, style: TextStyle(fontWeight: st.mode == 'other' ? FontWeight.w800 : FontWeight.w400)),
        if (Platform.isWindows) ...[
          const SizedBox(height: 6),
          const Text('Switching changes Windows\' output device, like the sound flyout does.', style: TextStyle(fontSize: 13)),
          const SizedBox(height: 16),
          RestartThxButton(engine: engine),
          const SizedBox(height: 16),
          StartWithWindows(engine: engine),
        ],
        if (Platform.isLinux) ...[
          const SizedBox(height: 6),
          const Text('Switching changes the default output, like the sound settings do.', style: TextStyle(fontSize: 13)),
          const SizedBox(height: 16),
          StartWithWindows(engine: engine),
        ],
      ]),
    );
    final right = Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
      BrutalCard(
        color: Palette.lavender,
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          const CardTitle('Profile'),
          const SizedBox(height: 12),
          Text(profile.title, style: const TextStyle(fontSize: 22, fontWeight: FontWeight.w800)),
          if (profile.mode != null) ...[const SizedBox(height: 8), ModeTag(profile.mode!)],
          const SizedBox(height: 16),
          BrutalButton(label: 'CHANGE PROFILE', color: Palette.yellow, onPressed: onChangeProfile),
        ]),
      ),
      const SizedBox(height: 24),
      BrutalCard(
        color: Palette.cream,
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          const CardTitle('Levels'),
          const SizedBox(height: 16),
          LevelMeter(label: 'PX7', value: st.hpPeak),
          const SizedBox(height: 6),
          const Text('What reaches your headphones, from openTHX or real THX.', style: TextStyle(fontSize: 13)),
          const SizedBox(height: 14),
          Container(
            width: double.infinity,
            padding: const EdgeInsets.all(12),
            decoration: BoxDecoration(color: Palette.white, border: Border.all(color: Palette.ink, width: 2)),
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Text(
                st.hpRmsDb < -90 ? 'AT YOUR EARS  —' : 'AT YOUR EARS  ${st.atEarsDb.toStringAsFixed(1)} dB',
                style: _mono.copyWith(fontSize: 20),
              ),
              const SizedBox(height: 4),
              Text(
                'Signal ${st.hpRmsDb < -90 ? '—' : '${st.hpRmsDb.toStringAsFixed(1)} dBFS'} (3 s average)  +  '
                'Px7 volume ${(st.hpVolume * 100).round()}% (${st.hpVolumeDb.toStringAsFixed(1)} dB)',
                style: const TextStyle(fontSize: 13),
              ),
              if (Platform.isWindows) ...[
                const SizedBox(height: 4),
                const Text('Switch OPENTHX / REAL THX and compare this number. 1 dB louder already sounds "better".',
                    style: TextStyle(fontSize: 13, fontWeight: FontWeight.w700)),
              ],
            ]),
          ),
          const SizedBox(height: 14),
          if (st.mode == 'openthx' || st.mode == 'bypass') ...[
            LevelMeter(label: 'IN', value: st.inPeak),
            const SizedBox(height: 6),
            Text(
                Platform.isLinux
                    ? "Audio arriving on openTHX. Volume follows each app's slider."
                    : 'Audio arriving on CABLE Input. Volume follows the Windows slider.',
                style: const TextStyle(fontSize: 13)),
            if (st.appName.isNotEmpty) ...[
              const SizedBox(height: 6),
              Text('${st.appName} volume ${(st.appVolume * 100).round()}%: applied after THX, like real THX.',
                  style: const TextStyle(fontSize: 13, fontWeight: FontWeight.w700)),
            ],
          ] else
            const Text('IN: not used in this mode (audio bypasses openTHX).', style: TextStyle(fontSize: 13)),
        ]),
      ),
    ]);
    return Columns(left: output, right: right, leftFlex: 1, rightFlex: 1);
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
    setState(() => message = full ? 'Approve the Windows prompt. Sound stops for a few seconds.' : 'Approve the Windows prompt.');
    final error = await widget.engine.restartThx(full: full);
    if (!mounted) return;
    setState(() => message = error ??
        (full
            ? 'Razer THX and Windows Audio restarted. Press pause and play in your music app to resume.'
            : 'Razer THX restarted. If it still has no effect, pause and play, or use FULL AUDIO RESTART.'));
  }

  @override
  Widget build(BuildContext context) {
    final busy = widget.engine.restartingThx;
    return Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
      Wrap(spacing: 12, runSpacing: 12, children: [
        BrutalButton(label: busy ? 'RESTARTING…' : 'RESTART RAZER THX', color: Palette.pink, onPressed: busy ? null : () => _restart(full: false)),
        BrutalButton(label: 'FULL AUDIO RESTART', color: Palette.white, onPressed: busy ? null : () => _restart(full: true)),
      ]),
      const SizedBox(height: 6),
      Text(message ?? 'If real THX is not taking effect. Full restart also restarts Windows Audio; playing apps need pause/play after.',
          style: const TextStyle(fontSize: 13)),
    ]);
  }
}

class _ModeLegend extends StatelessWidget {
  const _ModeLegend();

  @override
  Widget build(BuildContext context) {
    const items = [
      ('Stereo', "Razer's SPATIAL OFF: no virtual speakers, EQ or effects", Palette.white),
      ('Spatial', '8 virtual speakers', Palette.mint),
      ('Competitive', 'Per-game, pinpoint enemies', Palette.lavender),
      ('Environmental', 'Per-game, immersive rooms', Palette.rose),
    ];
    return LayoutBuilder(builder: (context, box) {
      final w = box.maxWidth < 360 ? box.maxWidth : (box.maxWidth - 10) / 2;
      return Wrap(spacing: 10, runSpacing: 10, children: [
        for (final (title, sub, color) in items)
          Container(
            width: w,
            padding: const EdgeInsets.all(10),
            decoration: BoxDecoration(color: color, border: Border.all(color: Palette.ink, width: 2)),
            child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
              Text(title, style: const TextStyle(fontWeight: FontWeight.w800)),
              Text(sub, style: const TextStyle(fontSize: 13)),
            ]),
          ),
      ]);
    });
  }
}

class LevelMeter extends StatelessWidget {
  const LevelMeter({super.key, required this.label, required this.value});

  final String label;
  final double value;

  @override
  Widget build(BuildContext context) {
    final db = 20 * math.log(math.max(value, 1e-5)) / math.ln10;
    final fill = ((db + 60) / 60).clamp(0.0, 1.0);
    return Row(children: [
      SizedBox(width: 44, child: Text(label, style: _mono.copyWith(fontSize: 13))),
      Expanded(
        child: Container(
          height: 22,
          decoration: BoxDecoration(color: Palette.white, border: Border.all(color: Palette.ink, width: 2)),
          child: FractionallySizedBox(
            alignment: Alignment.centerLeft,
            widthFactor: fill,
            child: Container(color: fill > 0.95 ? Palette.pink : Palette.blue),
          ),
        ),
      ),
      SizedBox(
        width: 84,
        child: Text(value <= 1e-5 ? '—' : '${db.toStringAsFixed(1)} dB', textAlign: TextAlign.right, style: _mono.copyWith(fontSize: 13)),
      ),
    ]);
  }
}

// ---- EQ ------------------------------------------------------------------------------

class EqPage extends StatelessWidget {
  const EqPage({super.key, required this.editor});

  final SettingsEditor editor;

  @override
  Widget build(BuildContext context) {
    final s = editor.settings;
    if (s == null) return const BrutalCard(child: Text('Loading settings…'));
    final gains = s.eq;
    final store = editor.profiles;
    final current = store.current;
    final presets = BrutalCard(
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        const CardTitle('Global EQ'),
        const SizedBox(height: 12),
        Wrap(spacing: 8, runSpacing: 8, children: [
          BrutalButton(label: 'NEW', color: Palette.mint, semanticLabel: 'New custom EQ profile', onPressed: editor.addProfile),
          BrutalButton(
            label: 'RENAME',
            onPressed: current.builtIn
                ? null
                : () async {
                    final name = await showDialog<String>(context: context, builder: (_) => RenameDialog(initial: current.name));
                    if (name != null) editor.renameProfile(name);
                  },
          ),
          BrutalButton(
            label: 'DELETE',
            color: Palette.pink,
            onPressed: current.builtIn
                ? null
                : () async {
                    final ok = await showDialog<bool>(context: context, builder: (_) => DeleteDialog(name: current.name));
                    if (ok == true) editor.deleteProfile();
                  },
          ),
          BrutalButton(label: '↑', semanticLabel: 'Move up', onPressed: store.selected == 0 ? null : () => editor.moveProfile(-1)),
          BrutalButton(
            label: '↓',
            semanticLabel: 'Move down',
            onPressed: store.selected == store.profiles.length - 1 ? null : () => editor.moveProfile(1),
          ),
        ]),
        const SizedBox(height: 16),
        for (var i = 0; i < store.profiles.length; i++) ...[
          BrutalButton(
            label: store.profiles[i].name.toUpperCase(),
            color: i == store.selected ? Palette.yellow : Palette.white,
            semanticLabel: '${store.profiles[i].name} EQ profile${i == store.selected ? ', selected' : ''}',
            onPressed: () => editor.selectProfile(i),
          ),
          const SizedBox(height: 10),
        ],
      ]),
    );
    final bands = BrutalCard(
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Row(children: [
          Expanded(child: CardTitle(current.name)),
          Text('-12 dB to +12 dB', style: _mono.copyWith(fontSize: 13)),
        ]),
        const SizedBox(height: 16),
        Container(
          decoration: BoxDecoration(color: Palette.cream, border: Border.all(color: Palette.ink, width: 3)),
          padding: const EdgeInsets.fromLTRB(8, 12, 8, 4),
          child: Column(children: [
            SizedBox(height: 110, width: double.infinity, child: CustomPaint(painter: EqCurve(gains))),
            SingleChildScrollView(
              scrollDirection: Axis.horizontal,
              child: Row(children: [
                for (var i = 0; i < 10; i++)
                  SizedBox(
                    width: 64,
                    child: Column(children: [
                      Text('${gains[i] > 0 ? '+' : ''}${gains[i].round()}', style: _mono.copyWith(fontSize: 13)),
                      SizedBox(
                        height: 170,
                        child: RotatedBox(
                          quarterTurns: 3,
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
                      Text(bandLabels[i], style: _mono.copyWith(fontSize: 13)),
                    ]),
                  ),
              ]),
            ),
          ]),
        ),
        const SizedBox(height: 20),
        Wrap(spacing: 16, runSpacing: 16, children: [
          for (final (effect, label, color) in [
            (Effect.bass, 'Bass boost', Palette.mint),
            (Effect.normalization, 'Sound normalization', Palette.lavender),
            (Effect.vocal, 'Vocal clarity', Palette.rose),
          ])
            EffectCard(editor: editor, effect: effect, label: label, color: color),
        ]),
      ]),
    );
    return Columns(left: presets, right: bands, leftFlex: 1, rightFlex: 3);
  }
}

class EqCurve extends CustomPainter {
  EqCurve(this.gains);

  final List<double> gains;

  @override
  void paint(Canvas canvas, Size size) {
    final mid = size.height / 2;
    final dash = Paint()
      ..color = Palette.ink
      ..strokeWidth = 1;
    for (var x = 0.0; x < size.width; x += 12) {
      canvas.drawLine(Offset(x, mid), Offset(x + 6, mid), dash);
    }
    final path = Path();
    for (var i = 0; i < gains.length; i++) {
      final x = size.width * (i + 0.5) / gains.length;
      final y = mid - gains[i] / 12 * (mid - 6);
      i == 0 ? path.moveTo(x, y) : path.lineTo(x, y);
    }
    canvas.drawPath(
        path,
        Paint()
          ..color = Palette.ink
          ..strokeWidth = 4
          ..style = PaintingStyle.stroke
          ..strokeJoin = StrokeJoin.round);
  }

  @override
  bool shouldRepaint(EqCurve old) => old.gains.toString() != gains.toString();
}

class EffectCard extends StatelessWidget {
  const EffectCard({super.key, required this.editor, required this.effect, required this.label, required this.color});

  final SettingsEditor editor;
  final Effect effect;
  final String label;
  final Color color;

  @override
  Widget build(BuildContext context) {
    final s = editor.settings!;
    final on = s.effectOn(effect);
    final level = (s.effectLevel(effect) * 100).round().clamp(EffectValue.min, EffectValue.max);
    return Container(
      width: 220,
      padding: const EdgeInsets.all(14),
      decoration: BoxDecoration(color: on ? color : Palette.disabled, border: Border.all(color: Palette.ink, width: 3)),
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
        Row(children: [
          Expanded(child: Text(label, style: const TextStyle(fontSize: 15, fontWeight: FontWeight.w800))),
          BrutalButton(
            label: on ? 'ON' : 'OFF',
            color: on ? Palette.ink : Palette.white,
            semanticLabel: label,
            onPressed: () => editor.setEffect(effect, on: !on),
          ),
        ]),
        const SizedBox(height: 6),
        Text('$level', style: _mono.copyWith(fontSize: 32)),
        // Razer's knob: whole numbers 10..100; off is the switch above.
        Slider(
          value: level.toDouble(),
          min: EffectValue.min.toDouble(),
          max: EffectValue.max.toDouble(),
          divisions: EffectValue.max - EffectValue.min,
          semanticFormatterCallback: (v) => '$label ${v.round()}',
          onChanged: (v) {
            if (v.round() != level) editor.setEffect(effect, value: v.round());
          },
        ),
      ]),
    );
  }
}

/// Hard-edged dialog frame used by the EQ profile dialogs.
class BrutalDialog extends StatelessWidget {
  const BrutalDialog({super.key, required this.title, required this.children});

  final String title;
  final List<Widget> children;

  @override
  Widget build(BuildContext context) => Dialog(
        backgroundColor: Colors.transparent,
        elevation: 0,
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 420),
          child: BrutalCard(
            child: Column(mainAxisSize: MainAxisSize.min, crossAxisAlignment: CrossAxisAlignment.stretch, children: [
              CardTitle(title),
              const SizedBox(height: 14),
              ...children,
            ]),
          ),
        ),
      );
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
    return BrutalDialog(title: 'Rename', children: [
      TextField(
        controller: controller,
        autofocus: true,
        maxLength: EqProfileStore.maxNameLength,
        onSubmitted: (_) => done(),
        decoration: const InputDecoration(
          filled: true,
          fillColor: Palette.white,
          border: OutlineInputBorder(borderRadius: BorderRadius.zero, borderSide: _border),
          enabledBorder: OutlineInputBorder(borderRadius: BorderRadius.zero, borderSide: _border),
          focusedBorder: OutlineInputBorder(borderRadius: BorderRadius.zero, borderSide: BorderSide(color: Palette.blue, width: 3)),
        ),
      ),
      const SizedBox(height: 8),
      Wrap(alignment: WrapAlignment.end, spacing: 12, runSpacing: 12, children: [
        BrutalButton(label: 'CANCEL', onPressed: () => Navigator.pop(context)),
        BrutalButton(label: 'SAVE', color: Palette.yellow, onPressed: done),
      ]),
    ]);
  }
}

/// Razer asks before deleting a custom EQ profile.
class DeleteDialog extends StatelessWidget {
  const DeleteDialog({super.key, required this.name});

  final String name;

  @override
  Widget build(BuildContext context) => BrutalDialog(title: 'Delete EQ profile', children: [
        Text(name, style: const TextStyle(fontSize: 18, fontWeight: FontWeight.w800)),
        const SizedBox(height: 16),
        Wrap(alignment: WrapAlignment.end, spacing: 12, runSpacing: 12, children: [
          BrutalButton(label: 'CANCEL', onPressed: () => Navigator.pop(context, false)),
          BrutalButton(label: 'DELETE', color: Palette.pink, onPressed: () => Navigator.pop(context, true)),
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
  int selected = 0;

  static const names = Calibration.names;
  static const short = Calibration.short;

  @override
  Widget build(BuildContext context) {
    final editor = widget.editor;
    final s = editor.settings;
    if (s == null) return const BrutalCard(child: Text('Loading settings…'));
    final speakers = s.speakers;
    if (speakers.isEmpty) return const BrutalCard(child: Text('This profile has no speaker layout.'));
    final sel = speakers[selected.clamp(0, speakers.length - 1)];
    final distance = ((speakers.first.range) * 100).clamp(0, 100).toDouble();
    final controls = BrutalCard(
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        const CardTitle('Calibration'),
        const SizedBox(height: 12),
        const Text('Place the virtual speakers where you hear them. Pick a speaker to set its angle, distance and volume. '
            'Distance below moves all speakers closer or further.'),
        const SizedBox(height: 16),
        Container(
          padding: const EdgeInsets.all(14),
          decoration: BoxDecoration(color: Palette.lavender, border: Border.all(color: Palette.ink, width: 3)),
          child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
            Row(children: [
              Expanded(child: Text(names[sel.channel.clamp(0, 7)], style: const TextStyle(fontWeight: FontWeight.w800))),
              Text('${sel.gainDb > 0 ? '+' : ''}${sel.gainDb.round()} dB', style: _mono),
            ]),
            Slider(
              value: sel.gainDb.clamp(Calibration.minGainDb, Calibration.maxGainDb).toDouble(),
              min: Calibration.minGainDb,
              max: Calibration.maxGainDb,
              divisions: 18,
              semanticFormatterCallback: (v) => '${names[sel.channel.clamp(0, 7)]} volume ${v.round()} dB',
              onChanged: (v) => editor.edit((x) => x.setSpeakerGain(sel.channel, v.roundToDouble())),
            ),
            if (sel.channel != 3) ...[
              Row(children: [
                const Expanded(child: Text('Angle', style: TextStyle(fontWeight: FontWeight.w800))),
                Text('${sel.azimuth.round()}°', style: _mono),
              ]),
              Builder(builder: (context) {
                final (lo, hi) = Calibration.sectors[sel.channel.clamp(0, 7)];
                return Slider(
                  value: sel.azimuth.clamp(lo, hi).toDouble(),
                  min: lo,
                  max: hi,
                  divisions: (hi - lo).round(),
                  semanticFormatterCallback: (v) => '${names[sel.channel.clamp(0, 7)]} angle ${v.round()} degrees',
                  onChanged: (v) => editor.edit((x) => x.setSpeakerAzimuth(sel.channel, v.roundToDouble())),
                );
              }),
              Row(children: [
                const Expanded(child: Text('Speaker distance', style: TextStyle(fontWeight: FontWeight.w800))),
                Text('${(sel.range * 100).round()}', style: _mono),
              ]),
              Slider(
                value: (sel.range * 100).clamp(0, 100).toDouble(),
                min: 0,
                max: 100,
                divisions: 100,
                semanticFormatterCallback: (v) => '${names[sel.channel.clamp(0, 7)]} distance ${v.round()}',
                onChanged: (v) => editor.edit((x) => x.setSpeakerRange(sel.channel, v.roundToDouble() / 100)),
              ),
            ],
          ]),
        ),
        const SizedBox(height: 16),
        Container(
          padding: const EdgeInsets.all(14),
          decoration: BoxDecoration(color: Palette.white, border: Border.all(color: Palette.ink, width: 3)),
          child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
            Row(children: [
              const Expanded(child: Text('Distance', style: TextStyle(fontWeight: FontWeight.w800))),
              Text('${distance.round()}', style: _mono),
            ]),
            Slider(
              value: distance,
              min: 0,
              max: 100,
              divisions: 100,
              semanticFormatterCallback: (v) => 'Distance ${v.round()}',
              onChanged: (v) => editor.edit((x) => x.setDistance(v.roundToDouble() / 100)),
            ),
          ]),
        ),
        const SizedBox(height: 16),
        Wrap(spacing: 12, runSpacing: 12, children: [
          BrutalButton(
            label: editor.engine.status.testChannel >= 0 ? 'STOP' : 'TEST',
            color: Palette.mint,
            semanticLabel: 'Play a test sound on every speaker',
            onPressed: () => editor.engine.status.testChannel >= 0 ? editor.engine.stopTest() : editor.engine.testSpeakers(),
          ),
          BrutalButton(
            label: 'RESET',
            color: Palette.pink,
            semanticLabel: 'Reset calibration to defaults',
            onPressed: () => editor.edit((x) => x.resetCalibration()),
          ),
        ]),
      ]),
    );
    final field = BrutalCard(
      color: Palette.cream,
      child: Center(
        child: SizedBox(
          width: 340,
          height: 340,
          child: Stack(children: [
            Positioned(
              left: 20,
              top: 20,
              child: Container(width: 300, height: 300, decoration: BoxDecoration(shape: BoxShape.circle, border: Border.all(color: Palette.ink, width: 3))),
            ),
            Positioned(
              left: 95,
              top: 95,
              child: Container(width: 150, height: 150, decoration: BoxDecoration(shape: BoxShape.circle, border: Border.all(color: Palette.ink, width: 2))),
            ),
            Positioned(
              left: 140,
              top: 140,
              child: Container(
                width: 60,
                height: 60,
                alignment: Alignment.center,
                decoration: BoxDecoration(color: Palette.yellow, shape: BoxShape.circle, border: Border.all(color: Palette.ink, width: 3)),
                child: const Text('YOU', style: TextStyle(fontWeight: FontWeight.w900)),
              ),
            ),
            for (final sp in speakers)
              if (sp.channel != 3) // the subwoofer has no position
                _speaker(sp, sp.channel == sel.channel),
          ]),
        ),
      ),
    );
    return Columns(left: controls, right: field);
  }

  Widget _speaker(Speaker sp, bool isSelected) {
    final r = 40 + (sp.range * 100).clamp(0, 100) * 1.2;
    final a = sp.azimuth * math.pi / 180;
    final x = 170 + r * math.sin(a), y = 170 - r * math.cos(a);
    return Positioned(
      left: x - 24,
      top: y - 24,
      child: BrutalButton(
        label: short[sp.channel.clamp(0, 7)],
        color: isSelected ? Palette.blue : Palette.white,
        size: const Size(48, 48),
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
      title = title[0].toUpperCase() + title.substring(1);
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

    Widget cell(String? file, String mode) {
      if (file == null) return const Text('—', style: TextStyle(fontWeight: FontWeight.w700));
      final active = file == st.profile;
      return Align(
        alignment: Alignment.centerLeft,
        child: BrutalButton(
          label: active ? 'ACTIVE' : 'USE',
          color: mode == 'Competitive' ? Palette.lavender : Palette.rose,
          selected: active,
          semanticLabel: '${ProfileName.parse(file).title} $mode',
          onPressed: active ? () {} : () => widget.engine.setProfile(file),
        ),
      );
    }

    return Container(
      decoration: block(),
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Container(
          padding: const EdgeInsets.all(16),
          decoration: const BoxDecoration(border: Border(bottom: _border)),
          child: Wrap(
            alignment: WrapAlignment.spaceBetween,
            crossAxisAlignment: WrapCrossAlignment.center,
            spacing: 12,
            runSpacing: 12,
            children: [
              const CardTitle('Game profiles'),
              SizedBox(
                width: 280,
                child: TextField(
                  onChanged: (v) => setState(() => query = v),
                  decoration: const InputDecoration(
                    hintText: 'Search games',
                    isDense: true,
                    filled: true,
                    fillColor: Palette.white,
                    contentPadding: EdgeInsets.symmetric(horizontal: 12, vertical: 14),
                    border: OutlineInputBorder(borderRadius: BorderRadius.zero, borderSide: _border),
                    enabledBorder: OutlineInputBorder(borderRadius: BorderRadius.zero, borderSide: _border),
                    focusedBorder: OutlineInputBorder(borderRadius: BorderRadius.zero, borderSide: BorderSide(color: Palette.blue, width: 3)),
                  ),
                ),
              ),
            ],
          ),
        ),
        for (final file in own)
          Container(
            color: file == st.profile ? Palette.mint : Palette.cream,
            padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 10),
            child: Row(children: [
              Expanded(child: Text(ProfileName.parse(file).title, style: const TextStyle(fontSize: 16, fontWeight: FontWeight.w800))),
              BrutalButton(
                label: file == st.profile ? 'ACTIVE' : 'USE',
                color: Palette.yellow,
                selected: file == st.profile,
                onPressed: () => widget.engine.setProfile(file),
              ),
            ]),
          ),
        Container(
          color: Palette.yellow,
          padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 10),
          decoration: null,
          child: const Row(children: [
            Expanded(flex: 3, child: Text('GAME', style: TextStyle(fontWeight: FontWeight.w900))),
            Expanded(flex: 2, child: Text('COMPETITIVE', style: TextStyle(fontWeight: FontWeight.w900))),
            Expanded(flex: 2, child: Text('ENVIRONMENTAL', style: TextStyle(fontWeight: FontWeight.w900))),
          ]),
        ),
        for (final g in rows)
          Container(
            padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 8),
            decoration: const BoxDecoration(border: Border(top: BorderSide(color: Palette.ink, width: 2))),
            child: Row(children: [
              Expanded(flex: 3, child: Text(g.title, style: const TextStyle(fontSize: 15, fontWeight: FontWeight.w700))),
              Expanded(flex: 2, child: cell(g.com, 'Competitive')),
              Expanded(flex: 2, child: cell(g.imm, 'Environmental')),
            ]),
          ),
        if (rows.isEmpty) const Padding(padding: EdgeInsets.all(20), child: Text('No games match.')),
      ]),
    );
  }
}

// ---- Per-app sound modes ----------------------------------------------------------

/// Razer-style app list: Stereo or THX Spatial Audio for every app, plus the
/// game's own THX modes for games Razer recognises by executable name.
class AppsPage extends StatelessWidget {
  const AppsPage({super.key, required this.engine});

  final EngineClient engine;

  static const modeLabels = {
    'stereo': 'Stereo',
    'spatial': 'THX Spatial Audio',
    'crisp': 'THX Crisp (no room)',
    'IMM': 'THX Environmental Mode',
    'COM': 'THX Competitive Mode',
  };

  Widget picker(AppMode a) {
    final game = a.modes.any((m) => m == 'IMM' || m == 'COM');
    return Container(
      height: 44,
      padding: const EdgeInsets.symmetric(horizontal: 12),
      decoration: block(shadow: 0, color: a.mode == 'IMM' || a.mode == 'COM' ? Palette.mint : Palette.white),
      child: DropdownButtonHideUnderline(
        child: DropdownButton<String>(
          value: a.modes.contains(a.mode) ? a.mode : null,
          isExpanded: true,
          style: const TextStyle(fontSize: 14, fontWeight: FontWeight.w700, color: Palette.ink),
          dropdownColor: Palette.white,
          items: [
            for (final m in a.modes.where((m) => m == 'stereo' || m == 'spatial' || m == 'crisp'))
              DropdownMenuItem(value: m, child: Text(modeLabels[m]!)),
            if (game)
              const DropdownMenuItem(
                enabled: false,
                value: '',
                child: Text('THX GAME PROFILE', style: TextStyle(fontSize: 12, fontWeight: FontWeight.w900, color: Color(0xFF666666))),
              ),
            for (final m in a.modes.where((m) => m == 'IMM' || m == 'COM'))
              DropdownMenuItem(value: m, child: Text(modeLabels[m]!)),
          ],
          onChanged: (m) {
            if (m != null && m.isNotEmpty) engine.setAppMode(a.name, m);
          },
        ),
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    final st = engine.status;
    return Container(
      decoration: block(),
      child: Column(crossAxisAlignment: CrossAxisAlignment.stretch, children: [
        Container(
          padding: const EdgeInsets.all(16),
          decoration: const BoxDecoration(color: Palette.cream, border: Border(bottom: _border)),
          child: Wrap(
            alignment: WrapAlignment.spaceBetween,
            crossAxisAlignment: WrapCrossAlignment.center,
            spacing: 12,
            runSpacing: 12,
            children: [
              const Column(crossAxisAlignment: CrossAxisAlignment.start, mainAxisSize: MainAxisSize.min, children: [
                CardTitle('Apps'),
                SizedBox(height: 6),
                Text('Each app plays in its own mode. Games in THX\'s list also get their game profile.'),
              ]),
              BrutalButton(label: 'IMPORT FROM RAZER THX', color: Palette.lavender, onPressed: engine.importRazer),
            ],
          ),
        ),
        for (final a in st.apps)
          Container(
            color: a.active ? Palette.cream : null,
            padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 8),
            decoration: const BoxDecoration(border: Border(top: BorderSide(color: Palette.ink, width: 2))),
            child: Row(children: [
              Expanded(
                // Razer greys apps that are not playing.
                child: Opacity(
                  opacity: a.active ? 1 : 0.55,
                  child: Wrap(crossAxisAlignment: WrapCrossAlignment.center, spacing: 8, runSpacing: 4, children: [
                    Text(a.game.isNotEmpty ? a.game : (a.title.isNotEmpty ? a.title : a.name),
                        style: const TextStyle(fontSize: 15, fontWeight: FontWeight.w700)),
                    if (a.game.isNotEmpty) const ModeTag('THX'),
                    if (a.active) const ModeTag('Playing', dim: true),
                  ]),
                ),
              ),
              const SizedBox(width: 12),
              SizedBox(width: 280, child: picker(a)),
              const SizedBox(width: 8),
              SizedBox(
                width: 44,
                child: a.active
                    ? null
                    : BrutalButton(
                        label: '\u00d7',
                        color: Palette.white,
                        size: const Size(44, 44),
                        semanticLabel: 'Remove ${a.title.isNotEmpty ? a.title : a.name}',
                        onPressed: () => engine.removeApp(a.name),
                      ),
              ),
            ]),
          ),
        if (st.apps.isEmpty) const Padding(padding: EdgeInsets.all(20), child: Text('No apps yet. Play something through openTHX.')),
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
    return BrutalButton(
      label: '${Platform.isLinux ? 'STARTS AT LOGIN' : 'STARTS WITH WINDOWS'}: ${on == true ? 'ON' : 'OFF'}',
      color: on == true ? Palette.mint : Palette.white,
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
