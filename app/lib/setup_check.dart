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

/// Checks the install with packaging/windows/check_setup.ps1,
/// packaging/linux/setup.sh --check or packaging/macos/setup.sh --check,
/// and fixes only what is missing.
class SetupCheck {
  SetupCheck(this.engine);

  final EngineClient engine;

  /// The platform script, or null when it is not next to the app.
  String? get script {
    final root = EngineClient.findRoot();
    final candidates = [
      if (root != null)
        ...(Platform.isWindows
            ? ['$root\\packaging\\windows\\check_setup.ps1']
            // macOS: the bundle's Contents/Resources, or the repo of a build tree.
            : Platform.isMacOS
                ? ['$root/packaging/macos/setup.sh']
                // Installed: the link setup.sh leaves in ~/.local/opt/openthx; build tree: the repo's.
                : ['$root/setup.sh', '$root/packaging/linux/setup.sh']),
      // The Arch package installs the tree here.
      if (Platform.isLinux) '/opt/openthx/packaging/linux/setup.sh',
    ];
    for (final s in candidates) {
      if (File(s).existsSync()) return s;
    }
    return null;
  }

  Future<List<SetupItem>> check() async {
    // At the app's start the engine is still connecting: wait for it, or the
    // default output item reads "engine not running" and is not fixed.
    for (var i = 0; i < 20 && engine.connection != EngineConnection.connected; i++) {
      await Future<void>.delayed(const Duration(milliseconds: 250));
    }
    return Platform.isWindows
        ? _windows(fix: false)
        : Platform.isMacOS
            ? _macCheck()
            : _linuxCheck();
  }

  /// Fixes what [items] report as missing; returns the check afterwards.
  /// [always] runs setup.sh install on macOS even when nothing is missing
  /// (after a new version; Linux always runs it).
  Future<List<SetupItem>> fix(List<SetupItem> items, {bool always = false}) async {
    bool broken(SetupItem i) => !i.ok && i.fix.isNotEmpty;
    if (Platform.isWindows) {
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
    if (Platform.isMacOS) {
      final error = always || items.any((i) => broken(i) && i.name != _defaultOutput) ? await _macFix() : null;
      if (items.any((i) => broken(i) && i.name == _defaultOutput)) {
        engine.setMode('openthx');
        await Future<void>.delayed(const Duration(milliseconds: 600)); // next status push
      }
      return [...await _macCheck(), ?error];
    }
    final error = await _linuxFix();
    return [...await _linuxCheck(), ?error];
  }

  /// The engine's item for the system's default output (openTHX's input).
  static final _defaultOutput = Platform.isWindows
      ? 'windows output'
      : Platform.isMacOS
          ? 'macos output'
          : 'default output';

  /// What the default output must be for openTHX to hear the apps.
  static final _sink = Platform.isWindows
      ? 'openthx (vb-cable)'
      : Platform.isMacOS
          ? 'the headphones openthx plays to' // the engine captures apps on them directly (no virtual device)
          : 'the openthx output';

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

  /// What only the running engine knows: whether the system plays into
  /// openTHX's input.
  List<SetupItem> _engineItems() {
    if (engine.connection != EngineConnection.connected) {
      return [SetupItem(name: _defaultOutput, ok: false, detail: 'engine not running, so not checked')];
    }
    final st = engine.status;
    return [
      st.mode == 'other'
          ? SetupItem(
              name: _defaultOutput, ok: false, detail: '"${st.defaultOutput.toLowerCase()}", not $_sink', fix: 'make $_sink the default output')
          : SetupItem(name: _defaultOutput, ok: true, detail: st.defaultOutput.toLowerCase()),
    ];
  }

  /// Runs setup.sh --check and turns its "✓ name: detail" / "✗ name: detail"
  /// lines into items (the same format on Linux and macOS).
  Future<List<SetupItem>> _shCheck(String s, SetupItem Function(String text, bool ok) item) async {
    final r = await Process.run(EngineClient.sysTool('bash'), [s, '--check']);
    return [
      for (final line in (r.stdout as String).split('\n'))
        if (line.startsWith('✓ ') || line.startsWith('✗ ')) item(line.substring(2), line.startsWith('✓')),
    ];
  }

  static (String, String) _split(String text) {
    final colon = text.indexOf(': ');
    return colon < 0 ? (text, '') : (text.substring(0, colon), text.substring(colon + 2));
  }

  Future<List<SetupItem>> _linuxCheck() async {
    final s = script;
    if (s == null) return const [SetupItem(name: 'setup.sh', ok: false, detail: 'not found: run packaging/linux/setup.sh from the repo once')];
    return _shCheck(s, _linuxItem);
  }

  static SetupItem _linuxItem(String text, bool ok) {
    final (name, detail) = _split(text);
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
  /// terminal; this returns when the terminal closes. Returns an item to show
  /// when no terminal ran it.
  Future<SetupItem?> _linuxFix() async {
    final s = script;
    if (s == null) return null; // the check already reports setup.sh missing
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
      final ProcessResult r;
      try {
        r = await Process.run(term, [...args, 'bash', '-c', run, s]);
      } on ProcessException {
        continue; // not installed
      }
      if (r.exitCode == 0) return null;
      return SetupItem(name: 'setup terminal', ok: false, detail: '$term exited with ${r.exitCode}: run "$s install" in a terminal');
    }
    return SetupItem(name: 'setup terminal', ok: false, detail: 'no terminal found: run "$s install" in a terminal');
  }

  Future<List<SetupItem>> _macCheck() async {
    final s = script;
    final items = s == null
        ? const [SetupItem(name: 'setup.sh', ok: false, detail: 'not found: packaging/macos/setup.sh is not next to the app')]
        : await _shCheck(s, _macItem);
    return [...items, ..._engineItems(), ..._captureItems()];
  }

  static SetupItem _macItem(String text, bool ok) {
    final (name, detail) = _split(text);
    // What setup.sh install does not do: Homebrew's own installer is
    // interactive, the DLL is the user's copy, a missing engine or THX host
    // has to be built, and the LaunchAgent is (re)loaded only with --login.
    final byHand = switch (name) {
      'homebrew' || 'thx dll' || 'launch agent' || 'macos' => true,
      'engine' => !detail.contains('quarantine'),
      _ => false,
    };
    return SetupItem(
      name: name,
      ok: ok,
      detail: detail,
      fix: ok || byHand ? '' : 'setup.sh installs or updates it',
      needs: ok || byHand ? const [] : const ['admin', 'download'],
    );
  }

  /// macOS asks once per app for "system audio recording" consent. The app
  /// cannot read that consent (TCC), so it only reports what the engine sees:
  /// an app plays but no sound comes in.
  List<SetupItem> _captureItems() {
    if (engine.connection != EngineConnection.connected) return const [];
    const name = 'system audio recording';
    final silent = [for (final a in engine.status.apps) if (a.active && a.capture == 'silent') a.title.isEmpty ? a.name : a.title];
    if (silent.isEmpty) return const [SetupItem(name: name, ok: true, detail: 'no playing app is silent')];
    return [
      SetupItem(
        name: name,
        ok: false,
        detail: '${silent.join(', ').toLowerCase()} plays but no sound comes in: allow openTHX in '
            'System Settings > Privacy & Security > Screen & System Audio Recording',
      ),
    ];
  }

  /// setup.sh may ask for a password (BlackHole's installer, coreaudiod), so it
  /// runs in Terminal. `open` returns at once and Terminal gives no exit code
  /// back, so the script it runs writes a marker file when setup.sh is done;
  /// this waits for that file (every 2 s, at most 10 min) and then the caller
  /// checks again. Returns an item to show when Terminal could not start it.
  Future<SetupItem?> _macFix() async {
    final s = script;
    if (s == null) return null; // the check already reports setup.sh missing
    String q(String v) => "'${v.replaceAll("'", r"'\''")}'";
    final dir = await Directory.systemTemp.createTemp('openthx-setup');
    final marker = File('${dir.path}/done');
    final command = File('${dir.path}/openthx-setup.command');
    await command.writeAsString('#!/bin/bash\n'
        '${q(s)} install --yes\n'
        'touch ${q(marker.path)}\n'
        'echo\n'
        'read -rp "openthx setup finished. press enter to close. "\n');
    await Process.run(EngineClient.sysTool('chmod'), ['+x', command.path]);
    final r = await Process.run(EngineClient.sysTool('open'), ['-a', 'Terminal', command.path]);
    if (r.exitCode != 0) {
      return SetupItem(name: 'setup terminal', ok: false, detail: 'terminal did not open: run "$s install" in a terminal');
    }
    for (var i = 0; i < 300 && !marker.existsSync(); i++) {
      await Future<void>.delayed(const Duration(seconds: 2));
    }
    if (!marker.existsSync()) {
      return const SetupItem(name: 'setup terminal', ok: false, detail: 'setup still running after 10 min: check setup again when it is done');
    }
    try {
      await dir.delete(recursive: true);
    } on FileSystemException {
      // Terminal may still hold the file; the temp folder is cleaned later.
    }
    return null;
  }
}
