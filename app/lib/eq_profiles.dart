import 'dart:convert';
import 'dart:io';

import 'settings.dart';

/// One effect knob of an EQ profile: whole number 10..100 plus its switch.
/// Razer's knob starts at dot 10 (`startedDot=10`), so 10 is the minimum;
/// "off" is the switch, not level 0. THX gets `value / 100`.
class EffectValue {
  const EffectValue(this.value, this.on);

  static const min = 10, max = 100;
  static const initial = EffectValue(55, false);

  final int value;
  final bool on;

  Map<String, Object> toJson() => {'value': value, 'isEnabled': on};

  static EffectValue fromJson(Object? j) {
    if (j is! Map) return initial;
    final v = j['value'];
    return EffectValue(v is num ? v.round().clamp(min, max) : initial.value, j['isEnabled'] == true);
  }
}

/// A Global EQ profile, as Razer's `eqProfile` entries: 10 band gains in
/// whole dB (-12..+12) plus bass boost, sound normalization and vocal clarity.
class EqProfile {
  EqProfile(this.name, List<int> bands, {this.builtIn = false, Map<Effect, EffectValue>? effects})
      : bands = [for (final b in bands) b.clamp(minDb, maxDb)],
        effects = {for (final e in Effect.values) e: effects?[e] ?? EffectValue.initial};

  static const minDb = -12, maxDb = 12;
  static const _keys = {Effect.bass: 'bassBoost', Effect.normalization: 'soundNormalization', Effect.vocal: 'voiceClarity'};

  String name;
  final bool builtIn;
  List<int> bands;
  final Map<Effect, EffectValue> effects;

  /// Writes the bands and the three effects, as Razer's setEQDataWithProfiles.
  void applyTo(ThxSettings s) {
    s.setEq([for (final b in bands) b.toDouble()]);
    for (final MapEntry(key: e, value: v) in effects.entries) {
      s.setEffect(e, on: v.on, level: v.value / 100);
    }
  }

  Map<String, Object> toJson() => {
        'name': name,
        'builtIn': builtIn,
        'bands': bands,
        for (final e in Effect.values) _keys[e]!: effects[e]!.toJson(),
      };

  static EqProfile fromJson(Map j) {
    final raw = j['bands'];
    final bands = [for (var i = 0; i < 10; i++) raw is List && i < raw.length && raw[i] is num ? (raw[i] as num).round() : 0];
    return EqProfile('${j['name'] ?? ''}', bands,
        builtIn: j['builtIn'] == true, effects: {for (final e in Effect.values) e: EffectValue.fromJson(j[_keys[e]])});
  }
}

/// Razer's Global EQ profile list (`eqProfileReducer`): built-in Default, Game,
/// Movie and Music plus named custom profiles, the selection, and their order.
class EqProfileStore {
  EqProfileStore(this.profiles, this.selected);

  /// Razer's first-run list (`ba`): the four built-ins and a flat "Custom 1".
  factory EqProfileStore.defaults() => EqProfileStore([
        for (final MapEntry(key: name, value: gains) in eqPresets.entries)
          EqProfile(name, [for (final g in gains) g.round()], builtIn: true),
        EqProfile('Custom 1', List.filled(10, 0)),
      ], 0);

  static const maxNameLength = 25;
  static final _customName = RegExp(r'^Custom (\d+)$');

  final List<EqProfile> profiles;
  int selected;

  EqProfile get current => profiles[selected];

  void select(int index) => selected = index.clamp(0, profiles.length - 1);

  /// A flat profile named "Custom N" (lowest free N), selected (Razer `no`/`uo`).
  EqProfile add() {
    final used = {for (final p in profiles) int.tryParse(_customName.firstMatch(p.name)?.group(1) ?? '')};
    var n = 1;
    while (used.contains(n)) {
      n++;
    }
    final p = EqProfile('Custom $n', List.filled(10, 0));
    profiles.add(p);
    selected = profiles.length - 1;
    return p;
  }

  /// Renames the selected custom profile. Like Razer, the name is trimmed and
  /// at most 25 characters; an empty name or one another profile already has
  /// keeps the old name. Returns whether the name changed.
  bool rename(String name) {
    if (current.builtIn) return false;
    var n = name.trim();
    if (n.length > maxNameLength) n = n.substring(0, maxNameLength).trim();
    if (n.isEmpty || n == current.name || profiles.any((p) => p.name == n)) return false;
    current.name = n;
    return true;
  }

  /// Deletes the selected custom profile and selects the one above it.
  bool delete() {
    if (current.builtIn || profiles.length < 2) return false;
    profiles.removeAt(selected);
    selected = selected == 0 ? 0 : selected - 1;
    return true;
  }

  /// Swaps the selected profile with its neighbour (-1 up, +1 down); Razer
  /// lets built-in profiles move too.
  bool move(int delta) {
    final to = selected + delta;
    if (to < 0 || to >= profiles.length) return false;
    final p = profiles[selected];
    profiles[selected] = profiles[to];
    profiles[to] = p;
    selected = to;
    return true;
  }

  /// New band gains for the selected profile. A built-in profile is not
  /// changed: a new "Custom N" with these bands (and default effects) is
  /// added and selected instead, as Razer's `io`. Returns whether it forked.
  bool setBands(List<int> bands) {
    final fork = current.builtIn;
    if (fork) add();
    current.bands = [for (final b in bands) b.clamp(EqProfile.minDb, EqProfile.maxDb)];
    return fork;
  }

  /// Knob changes edit the selected profile in place, built-in or not (Razer `so`).
  void setEffect(Effect e, EffectValue v) =>
      current.effects[e] = EffectValue(v.value.clamp(EffectValue.min, EffectValue.max), v.on);

  Map<String, Object> toJson() => {'selectedIndex': selected, 'profiles': [for (final p in profiles) p.toJson()]};

  /// Reads a saved list, or Razer's defaults if the file is missing or broken.
  static EqProfileStore load(File file) {
    try {
      final j = jsonDecode(file.readAsStringSync());
      final list = [for (final p in j['profiles'] as List) EqProfile.fromJson(p as Map)];
      if (list.isEmpty) return EqProfileStore.defaults();
      final sel = j['selectedIndex'];
      return EqProfileStore(list, sel is int ? sel.clamp(0, list.length - 1) : 0);
    } catch (_) {
      return EqProfileStore.defaults();
    }
  }

  void save(File file) {
    file.parent.createSync(recursive: true);
    file.writeAsStringSync(const JsonEncoder.withIndent('  ').convert(toJson()));
  }
}
