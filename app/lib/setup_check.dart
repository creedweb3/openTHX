import 'dart:convert';
import 'dart:io';

import 'engine.dart';

/// One requirement of an openTHX install, as the platform's check reports it.
class SetupItem {
  const SetupItem({required this.name, required this.ok, this.detail = '', this.fix = '', this.needs = const []});

  final String name;
  final bool ok;
  final String detail;

  /// What fixing does ("" when it can only be fixed by hand).
  final String fix;

  /// "admin", "download" and/or "reboot".
  final List<String> needs;
}

/// Checks the install with packaging/windows/check_setup.ps1 or
/// packaging/linux/setup.sh --check, and fixes only what is missing.
class SetupCheck {
  SetupCheck(this.engine);

  final EngineClient engine;

  /// The platform script, or null when it is not next to the app.
  String? get script {
    final root = EngineClient.findRoot();
    if (root == null) return null;
    final candidates = Platform.isWindows
        ? ['$root\\packaging\\windows\\check_setup.ps1']
        // Installed: the link setup.sh leaves in ~/.local/opt/openthx; build tree: the repo's.
        : ['$root/setup.sh', '$root/packaging/linux/setup.sh'];
    for (final s in candidates) {
      if (File(s).existsSync()) return s;
    }
    return null;
  }

  Future<List<SetupItem>> check() => Platform.isWindows ? _windows(fix: false) : _linuxCheck();

  /// Fixes what [items] report as missing; returns the check afterwards.
  Future<List<SetupItem>> fix(List<SetupItem> items) async {
    if (Platform.isWindows) {
      bool broken(SetupItem i) => !i.ok && i.fix.isNotEmpty;
      final after = await _windows(fix: true);
      // Files changed under the engine (cable format, DLL, profiles, output):
      // start a fresh one on them.
      if (items.any((i) => broken(i) && i.name != _defaultOutput)) await engine.restartEngine();
      for (var i = 0; i < 20 && engine.connection != EngineConnection.connected; i++) {
        await Future<void>.delayed(const Duration(milliseconds: 250));
      }
      if (items.any((i) => broken(i) && i.name == _defaultOutput)) {
        engine.setMode('openthx');
        await Future<void>.delayed(const Duration(milliseconds: 600)); // next status push
      }
      return [...after.where((i) => i.name != _defaultOutput), ..._engineItems()];
    }
    await _linuxFix();
    return _linuxCheck();
  }

  static const _defaultOutput = 'windows output';

  Future<List<SetupItem>> _windows({required bool fix}) async {
    final s = script;
    if (s == null) return const [SetupItem(name: 'check script', ok: false, detail: 'packaging\\windows\\check_setup.ps1 missing')];
    final r = await Process.run(EngineClient.sysTool('powershell'), ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', s, if (fix) '-Fix']);
    final lines = (r.stdout as String).trim().split('\n');
    try {
      final list = (jsonDecode(lines.last) as List).cast<Map<String, dynamic>>();
      return [
        for (final j in list)
          SetupItem(
            name: j['name'] as String,
            ok: j['ok'] as bool,
            detail: j['detail'] as String? ?? '',
            fix: j['fix'] as String? ?? '',
            needs: (j['needs'] as List? ?? const []).cast<String>(),
          ),
        if (!fix) ..._engineItems(),
      ];
    } catch (_) {
      // Not JSON, or not the expected shape: show what the script said.
      return [SetupItem(name: 'check script', ok: false, detail: '${r.stderr}'.trim().toLowerCase())];
    }
  }

  /// What only the running engine knows: whether Windows plays into the cable.
  List<SetupItem> _engineItems() {
    if (engine.connection != EngineConnection.connected) {
      return const [SetupItem(name: _defaultOutput, ok: false, detail: 'engine not running, so not checked')];
    }
    final st = engine.status;
    return [
      st.mode == 'other'
          ? SetupItem(
              name: _defaultOutput, ok: false, detail: '"${st.defaultOutput.toLowerCase()}", not the cable', fix: 'make cable input the default output')
          : SetupItem(name: _defaultOutput, ok: true, detail: st.defaultOutput.toLowerCase()),
    ];
  }

  Future<List<SetupItem>> _linuxCheck() async {
    final s = script;
    if (s == null) return const [SetupItem(name: 'setup.sh', ok: false, detail: 'not found: run packaging/linux/setup.sh from the repo once')];
    final r = await Process.run(EngineClient.sysTool('bash'), [s, '--check']);
    return [
      for (final line in (r.stdout as String).split('\n'))
        if (line.startsWith('✓ ') || line.startsWith('✗ '))
          _linuxItem(line.substring(2), line.startsWith('✓')),
    ];
  }

  static SetupItem _linuxItem(String text, bool ok) {
    final colon = text.indexOf(': ');
    final name = colon < 0 ? text : text.substring(0, colon);
    final detail = colon < 0 ? '' : text.substring(colon + 2);
    // setup.sh only prints the rice lines to add; it does not edit them.
    final rice = const ['waybar', 'hyprland bind', 'mako rule', 'wallust'].contains(name);
    return SetupItem(
      name: name,
      ok: ok,
      detail: detail,
      fix: ok ? '' : (rice ? '' : 'setup.sh installs or updates it'),
      needs: ok || rice ? const [] : const ['admin', 'download'],
    );
  }

  /// setup.sh asks for sudo and pacman confirms itself, so it runs in a
  /// terminal; this returns when the terminal closes.
  Future<void> _linuxFix() async {
    final s = script;
    if (s == null) return;
    const run = r'"$0" install --yes; echo; read -rp "openthx setup finished. press enter to close. "';
    final env = Platform.environment['TERMINAL'];
    final terminals = <(String, List<String>)>[
      if (env != null && env.isNotEmpty) (env, ['-e']),
      ('kitty', []),
      ('foot', []),
      ('alacritty', ['-e']),
      ('wezterm', ['start', '--']),
      ('konsole', ['-e']),
      ('xterm', ['-e']),
    ];
    for (final (term, args) in terminals) {
      try {
        await Process.run(term, [...args, 'bash', '-c', run, s]);
        return;
      } on ProcessException {
        continue; // not installed
      }
    }
  }
}
