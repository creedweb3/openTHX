import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter/foundation.dart';

/// Snapshot of the engine's state, as pushed on its control port.
class EngineStatus {
  const EngineStatus({
    this.profile = '',
    this.mode = 'openthx',
    this.thxAvailable = false,
    this.input = '',
    this.output = '',
    this.defaultOutput = '',
    this.profiles = const [],
    this.inPeak = 0,
    this.outPeak = 0,
    this.gain = 0,
    this.underruns = 0,
    this.hpPeak = 0,
    this.hpRmsDb = -120,
    this.hpVolume = 0,
    this.hpVolumeDb = 0,
    this.appVolume = 1,
    this.outVolume = 1,
    this.appName = '',
    this.apps = const [],
    this.settingsVersion = 0,
    this.testChannel = -1,
    this.cableChannels = 0,
    this.outputs = const [],
  });

  factory EngineStatus.fromJson(Map<String, dynamic> j) => EngineStatus(
        profile: j['profile'] as String? ?? '',
        mode: j['mode'] as String? ?? 'openthx',
        thxAvailable: j['thx_available'] as bool? ?? false,
        input: j['input'] as String? ?? '',
        output: j['output'] as String? ?? '',
        defaultOutput: j['default_output'] as String? ?? '',
        profiles: (j['profiles'] as List?)?.whereType<String>().toList() ?? const [],
        inPeak: (j['in_peak'] as num?)?.toDouble() ?? 0,
        outPeak: (j['out_peak'] as num?)?.toDouble() ?? 0,
        gain: (j['gain'] as num?)?.toDouble() ?? 0,
        underruns: j['underruns'] as int? ?? 0,
        hpPeak: (j['hp_peak'] as num?)?.toDouble() ?? 0,
        hpRmsDb: (j['hp_rms_db'] as num?)?.toDouble() ?? -120,
        hpVolume: (j['hp_volume'] as num?)?.toDouble() ?? 0,
        hpVolumeDb: (j['hp_volume_db'] as num?)?.toDouble() ?? 0,
        appVolume: (j['app_volume'] as num?)?.toDouble() ?? 1,
        outVolume: (j['out_volume'] as num?)?.toDouble() ?? 1,
        appName: j['app_name'] as String? ?? '',
        apps: [
          for (final a in (j['apps'] as List? ?? const []).whereType<Map<String, dynamic>>())
            if (a['name'] is String)
            AppMode(
              name: a['name'] as String,
              mode: a['mode'] as String? ?? 'spatial',
              game: a['game'] as String? ?? '',
              modes: (a['modes'] as List? ?? const []).whereType<String>().toList(),
              title: a['title'] as String? ?? '',
              active: a['active'] as bool? ?? false,
              peak: (a['peak'] as num?)?.toDouble() ?? 0,
              capture: a['capture'] as String? ?? 'ok',
              volume: (a['volume'] as num?)?.toDouble(),
            ),
        ],
        settingsVersion: j['settings_version'] as int? ?? 0,
        testChannel: j['test_channel'] as int? ?? -1,
        cableChannels: j['cable_channels'] as int? ?? 0,
        outputs: (j['outputs'] as List?)?.whereType<String>().toList() ?? const [],
      );

  final String profile;
  final String mode;
  final bool thxAvailable;
  final String input;
  final String output;

  /// Windows' current default playback device.
  final String defaultOutput;
  final List<String> profiles;
  final double inPeak;
  final double outPeak;
  final double gain;
  final int underruns;

  /// What reaches the headphones in any mode (openTHX or real THX): peak,
  /// 3-second loudness in dBFS, and the headphones' own volume.
  final double hpPeak;
  final double hpRmsDb;
  final double hpVolume;
  final double hpVolumeDb;

  /// Volume of the app playing into the cable (e.g. TIDAL's own slider), which
  /// the engine applies after THX, as Windows does with real THX.
  final double appVolume;
  final String appName;

  /// openTHX's own volume (0..1, as the system shows it): the cable's slider on
  /// Windows, the openTHX sink's on Linux, the bar's own on macOS. As with
  /// Razer THX, a change of it is passed on to the headphones' volume.
  final double outVolume;

  /// Razer-style per-app sound modes (Razer's list plus apps seen playing).
  final List<AppMode> apps;

  /// Changes whenever the engine replaces the settings in use.
  final int settingsVersion;

  /// Speaker playing a test sound now (THX channel order), or -1.
  final int testChannel;

  /// Channels of the VB-Cable (8 when set up for 7.1 games).
  final int cableChannels;

  /// Devices openTHX can play to.
  final List<String> outputs;

  /// Loudness at the ears, relative to full scale at 100 % volume.
  double get atEarsDb => hpRmsDb + hpVolumeDb;
}

/// An app and its sound mode: "stereo", "spatial", or for a game in Razer's
/// table "IMM" (THX Environmental Mode) / "COM" (THX Competitive Mode).
class AppMode {
  const AppMode(
      {required this.name,
      required this.mode,
      this.game = '',
      this.modes = const [],
      this.title = '',
      this.active = false,
      this.peak = 0,
      this.capture = 'ok',
      this.volume});

  /// The app's own volume (0..1, as the system's mixer shows it) while it
  /// plays through openTHX, else null.
  final double? volume;

  /// The engine's capture watchdog: "ok", "reconnecting" (a silent capture
  /// is being replaced) or "silent" (the system says it plays, no sound comes in).
  final String capture;

  final String name;
  final String mode;

  /// The program's own description (Razer's list shows it), else the exe name.
  final String title;

  /// Playing through openTHX now.
  final bool active;

  /// Its input peak (0..1) over the last moments, 0 when not playing.
  final double peak;

  /// The game's name when Razer's table lists this executable, else empty.
  final String game;

  /// Modes this app can use.
  final List<String> modes;
}

enum EngineConnection { starting, connected, failed }

/// Talks to openthx-engine over line-delimited JSON on 127.0.0.1:47800 and
/// starts the engine if it is not already running.
class EngineClient extends ChangeNotifier {
  static const port = 47800;
  static const _maxLine = 1 << 20;

  EngineStatus status = const EngineStatus();
  EngineConnection connection = EngineConnection.starting;
  String? error;

  Socket? _socket;
  Process? _process;
  bool _engineExited = false;
  Timer? _retry;
  int _attempts = 0;

  /// The engine's last lines of stderr, shown when it does not start.
  final List<String> engineLog = [];
  bool _gotStatus = false; // on this connection
  int _dropsWithoutStatus = 0; // a leftover engine (another token) drops us at once

  Future<void> start() => _connect();

  Future<void> _connect() async {
    try {
      final s = await Socket.connect(InternetAddress.loopbackIPv4, port, timeout: const Duration(milliseconds: 500));
      _socket = s;
      _gotStatus = false;
      // The engine serves nothing until it gets the token it wrote at start.
      s.write('${jsonEncode({'cmd': 'auth', 'token': _controlToken()})}\n');
      connection = EngineConnection.connected;
      error = null;
      notifyListeners();
      // A line longer than any real message (the engine's are a few KB) ends
      // the connection instead of growing in memory.
      var unterminated = 0;
      s.cast<List<int>>().where((chunk) {
        final nl = chunk.lastIndexOf(10);
        unterminated = nl < 0 ? unterminated + chunk.length : chunk.length - nl - 1;
        if (unterminated <= _maxLine) return true;
        s.destroy();
        return false;
      }).transform(const Utf8Decoder(allowMalformed: true)).transform(const LineSplitter()).listen(
        (line) {
          final Map<String, dynamic> msg;
          try {
            msg = jsonDecode(line) as Map<String, dynamic>;
          } catch (_) {
            return; // not a message of the engine's: skip the line, keep the connection
          }
          switch (msg['type']) {
            case 'status':
              _gotStatus = true;
              _dropsWithoutStatus = 0;
              final previous = status;
              try {
                status = EngineStatus.fromJson(msg);
              } catch (_) {
                return; // a field of the wrong type: keep the last good status
              }
              if (status.profile != previous.profile || status.settingsVersion != previous.settingsVersion) settingsVersion++;
              notifyListeners();
            case 'settings':
              _settings?.complete(msg);
              _settings = null;
          }
        },
        onDone: _lost,
        onError: (_) => _lost(),
      );
    } on SocketException {
      // First start: setup is still making the Wine prefix (it runs in a
      // terminal beside the app). An engine started now finds no DLL and
      // stops; wait for setup instead of spending the attempts on that.
      if (!Platform.isWindows && !_prefixReady()) {
        connection = EngineConnection.starting;
        error = null;
        notifyListeners();
        _retry = Timer(const Duration(seconds: 1), _connect);
        return;
      }
      if (_attempts == 0 || _engineExited) await _launch();
      _attempts++;
      if (_attempts > 40) {
        connection = EngineConnection.failed;
        error ??= Platform.isWindows
            ? 'The engine did not start. Check that VB-Cable and your headphones are connected.'
            : Platform.isMacOS
                ? 'The engine did not start. Check that Wine is installed and your headphones are connected '
                    '(log: ~/Library/Logs/openthx-engine.log when it starts at login).'
                : 'The engine did not start. Check that PipeWire is running, Wine is set up and your headphones are connected '
                '(log: journalctl --user -u $systemdUnit when it starts at login).';
        notifyListeners();
        return;
      }
      _retry = Timer(const Duration(milliseconds: 250), _connect);
    }
  }

  /// Try again from scratch, as the engine box's button asks.
  Future<void> startEngine() async {
    _retry?.cancel();
    _socket?.destroy();
    _socket = null;
    error = null;
    engineLog.clear();
    connection = EngineConnection.starting;
    notifyListeners();
    // A leftover engine (from an app that was killed) holds the port and
    // makes every new one stop; clear the way, then start afresh.
    try {
      await (Platform.isWindows
          ? Process.run(sysTool('taskkill'), ['/IM', 'openthx-engine.exe', '/F'])
          : Process.run(sysTool('pkill'), ['-x', 'openthx-engine']));
    } on ProcessException {
      // no such tool: the launch below still tries
    }
    await Future<void>.delayed(const Duration(milliseconds: 800));
    _engineExited = true;
    _attempts = 0;
    _connect();
  }

  void _lost() {
    if (restartingThx || _quitting) return; // restartThx() reconnects itself
    _socket = null;
    // Dropped before any status: an engine with another token holds the
    // port (left over from an app that was killed). Twice, and it goes.
    if (!_gotStatus && ++_dropsWithoutStatus >= 2) {
      _dropsWithoutStatus = 0;
      startEngine();
      return;
    }
    connection = EngineConnection.starting;
    // The engine exits when its audio devices go away (sleep, Bluetooth
    // reconnect, audio restart); start a fresh one. If it is still running,
    // just reconnect without launching a second engine. The Linux engine
    // never relaunches itself, and starting the systemd unit again is
    // harmless, so there it is always started afresh.
    _attempts = _engineExited || Platform.isLinux ? 0 : 1;
    notifyListeners();
    _retry = Timer(const Duration(seconds: 1), _connect);
  }

  /// The engine's control token, from profiles/control.token ('' until the
  /// engine has written it; the engine then drops us and we retry).
  String _controlToken() {
    final root = _findRoot();
    if (root == null) return '';
    final f = File('$root${Platform.pathSeparator}profiles${Platform.pathSeparator}control.token');
    try {
      return f.existsSync() ? f.readAsStringSync().trim() : '';
    } on FileSystemException {
      return '';
    }
  }

  /// The engine lives in `root/engine` with profiles in `root/profiles`, where
  /// root is found by walking up from this executable (or OPENTHX_ROOT).
  /// On Linux, when the systemd user unit is enabled, systemd starts it.
  Future<void> _launch() async {
    final root = _findRoot();
    if (root == null) {
      error = 'Could not find the openTHX engine next to the app.';
      return;
    }
    if (Platform.isLinux && await startsWithWindows()) {
      final r = await Process.run(sysTool('systemctl'), ['--user', 'start', systemdUnit]);
      if (r.exitCode != 0) error = 'systemctl could not start $systemdUnit: ${r.stderr}'.trim();
      return;
    }
    if (Platform.isMacOS && await startsWithWindows()) {
      final r = await Process.run(sysTool('launchctl'), ['start', launchAgent]);
      if (r.exitCode != 0) error = 'launchctl could not start $launchAgent: ${r.stderr}'.trim();
      return;
    }
    // An entry written by an older version starts the engine itself, with a
    // console window at login: rewrite it to use the launcher.
    if (Platform.isWindows && await startsWithWindows()) await setStartWithWindows(true);
    try {
      final saved = File('$root${Platform.pathSeparator}profiles${Platform.pathSeparator}output.txt');
      final out = saved.existsSync() ? saved.readAsStringSync().trim() : '';
      _process = await Process.start(
          _engineExe(root),
          [
            '--profiles',
            'profiles',
            '--managed', // started by this app (Windows: no relaunching itself; the app does that)
            if (out.isNotEmpty) ...['--out', out],
          ],
          workingDirectory: root,
          environment: Platform.isWindows ? null : _wineEnvironment());
      _engineExited = false;
      _process!.stderr.transform(utf8.decoder).transform(const LineSplitter()).listen((t) {
        debugPrint('[engine] $t');
        engineLog.add(t);
        if (engineLog.length > 12) engineLog.removeAt(0);
        if (connection == EngineConnection.failed) notifyListeners();
      });
      _process!.exitCode.then((_) => _engineExited = true);
    } on ProcessException catch (e) {
      error = 'Could not start the engine: ${e.message}';
    }
  }

  /// The openTHX folder (holding `engine` and `profiles`), or null.
  /// On macOS that is the bundle's Contents/Resources (or the repo root when
  /// run from a build tree).
  static String? findRoot() => _findRoot();

  /// The openTHX folder (engine, profiles), or null when not found.
  static String? get root => _findRoot();

  static String? _findRoot() {
    final env = Platform.environment['OPENTHX_ROOT'];
    if (env != null) return env;
    final exe = Platform.resolvedExecutable;
    final sep = Platform.pathSeparator;
    var dir = File(exe).parent;
    // Only the install layouts: the app's own folder (Windows), its parent
    // (Linux: root/app/openthx; macOS: the bundle's Contents/Resources), or
    // the repo root of a build tree (root/app/build/...). Never any other
    // folder further up, where someone could plant an engine.
    for (var i = 0; i < (Platform.isMacOS ? 10 : 8); i++) {
      final buildTree = exe.startsWith('${dir.path}${sep}app${sep}build$sep');
      if (i <= 1 || buildTree) {
        if (_enginePath(dir.path) != null) return dir.path;
        // openTHX.app/Contents/MacOS/openthx -> openTHX.app/Contents/Resources.
        if (Platform.isMacOS && _enginePath('${dir.path}/Resources') != null) return '${dir.path}/Resources';
      }
      dir = dir.parent;
    }
    // Linux install folder (docs/LINUX_PORT.md section 4).
    final home = Platform.environment['HOME'];
    if (Platform.isLinux && home != null && _enginePath('$home/.local/opt/openthx') != null) return '$home/.local/opt/openthx';
    return null;
  }

  /// A system tool by its absolute path, never looked up through PATH or this
  /// app's folder (Windows searches the app's folder first, so a file planted
  /// there would run instead, even elevated).
  static String sysTool(String name) {
    if (Platform.isWindows) {
      final sys = '${Platform.environment['SystemRoot'] ?? r'C:\Windows'}\\System32';
      return name == 'powershell' ? '$sys\\WindowsPowerShell\\v1.0\\powershell.exe' : '$sys\\$name.exe';
    }
    for (final d in ['/usr/bin', '/bin', '/usr/sbin', '/sbin']) {
      if (File('$d/$name').existsSync()) return '$d/$name';
    }
    return name;
  }

  /// The engine executable under [root], or null. On Linux a build tree has
  /// it in `engine/linux` (engine/linux/build.sh); on macOS it is always in
  /// `engine/macos` (engine/macos/build.sh, also inside the bundle).
  static String? _enginePath(String root) {
    final candidates = Platform.isWindows
        ? ['$root\\engine\\openthx-engine.exe']
        : Platform.isMacOS
            ? ['$root/engine/macos/openthx-engine']
            : ['$root/engine/openthx-engine', '$root/engine/linux/openthx-engine'];
    for (final exe in candidates) {
      if (File(exe).existsSync()) return exe;
    }
    return null;
  }

  /// The engine to start for [root]; on Linux OPENTHX_ENGINE overrides it.
  static String _engineExe(String root) =>
      (Platform.isLinux ? Platform.environment['OPENTHX_ENGINE'] : null) ??
      _enginePath(root) ??
      '$root${Platform.pathSeparator}engine${Platform.pathSeparator}openthx-engine${Platform.isWindows ? '.exe' : ''}';

  /// Wine settings for the THX host (docs/LINUX_PORT.md section 3.6,
  /// docs/MACOS_PORT.md), unless set already. On macOS, PATH also gets the
  /// Gcenx Wine build (/Applications/Wine*.app) and Homebrew, which an app
  /// started from Finder does not have.
  /// True once setup has put RZTHXHPAPO.dll into the Wine prefix.
  static bool _prefixReady() {
    final prefix = _wineEnvironment()['WINEPREFIX']!;
    return File('$prefix/drive_c/windows/system32/RZTHXHPAPO.dll').existsSync();
  }

  static Map<String, String> _wineEnvironment() {
    final home = Platform.environment['HOME'];
    final env = {
      'WINEPREFIX': Platform.environment['WINEPREFIX'] ??
          (Platform.isMacOS ? '$home/Library/Application Support/openthx/wine' : '$home/.local/share/openthx/wine'),
      'WINEDEBUG': Platform.environment['WINEDEBUG'] ?? '-all',
    };
    if (Platform.isMacOS) env['PATH'] = _macPath();
    return env;
  }

  /// PATH with every /Applications/Wine*.app's wine/bin and Homebrew's bin.
  static String _macPath() {
    final dirs = <String>[];
    try {
      for (final e in Directory('/Applications').listSync()) {
        final name = e.uri.pathSegments.where((s) => s.isNotEmpty).last;
        if (name.startsWith('Wine') && name.endsWith('.app')) dirs.add('${e.path}/Contents/Resources/wine/bin');
      }
    } on FileSystemException {
      // no /Applications: Wine must then be on PATH already
    }
    dirs.addAll(['/opt/homebrew/bin', '/usr/local/bin']);
    // The system's own folders first, so nothing in a user-writable folder
    // can stand in for a system tool; Wine's folders only add `wine` itself.
    const system = ['/usr/bin', '/bin', '/usr/sbin', '/sbin'];
    final current = (Platform.environment['PATH'] ?? '').split(':').where((d) => d.isNotEmpty && !system.contains(d));
    return {...system, ...dirs, ...current}.join(':');
  }

  void _send(Map<String, Object> msg) => _socket?.write('${jsonEncode(msg)}\n');

  /// Bumped whenever the engine switches to other settings, so editors reload.
  int settingsVersion = 0;
  Completer<Map<String, dynamic>>? _settings;

  /// The stream, device and comm settings in use, as protobuf bytes.
  Future<(Uint8List, Uint8List, Uint8List)> fetchSettings() async {
    _settings ??= Completer();
    final pending = _settings!;
    _send({'cmd': 'get_settings'});
    final msg = await pending.future.timeout(const Duration(seconds: 3));
    try {
      return (
        base64Decode(msg['stream'] as String),
        base64Decode(msg['device'] as String),
        base64Decode(msg['comm'] as String? ?? ''),
      );
    } catch (_) {
      // Malformed reply: handled as no reply (the caller retries).
      throw TimeoutException('malformed settings reply');
    }
  }

  /// Apply edited settings (EQ, effects, calibration).
  void sendSettings(Uint8List stream, Uint8List device, Uint8List comm) => _send({
        'cmd': 'set_settings',
        'stream': base64Encode(stream),
        'device': base64Encode(device),
        'comm': base64Encode(comm),
      });

  void setProfile(String name) => _send({'cmd': 'set_profile', 'name': name});

  /// Forget an app that is not playing (Razer's close icon).
  void removeApp(String app) => _send({'cmd': 'remove_app', 'app': app});

  /// Test sound on one speaker, or on every speaker in Razer's order.
  void testSpeakers([int? channel]) => _send({'cmd': 'test', 'channel': ?channel});

  void stopTest() => _send({'cmd': 'test_stop'});

  /// Sound mode used while [app] plays (see [AppMode]).
  void setAppMode(String app, String mode) => _send({'cmd': 'set_app_mode', 'app': app, 'mode': mode});

  /// Move a volume bar: 'device' (the headphones), 'openthx', or 'app' with [app].
  void setVolume(String target, double value, {String? app}) =>
      _send({'cmd': 'set_volume', 'target': target, 'app': ?app, 'value': value.clamp(0.0, 1.0)});

  /// Copy Razer THX's current settings and app modes into openTHX.
  void importRazer() => _send({'cmd': 'import_razer'});

  bool restartingThx = false;

  /// Windows only: restart the THX service (UAC prompt). With [full], also
  /// Windows Audio, which invalidates every playing stream, so the engine is
  /// restarted too. Returns an error message, or null on success.
  Future<String?> restartThx({bool full = false}) async {
    restartingThx = true;
    notifyListeners();
    try {
      // The elevated command is passed inline (encoded), not as a script file
      // in this folder that another process could swap before the UAC prompt.
      final script = "\$ErrorActionPreference = 'Stop'; Restart-Service -Name RzThxSrv -Force"
          "${full ? '; Restart-Service -Name Audiosrv -Force' : ''}";
      final utf16 = Uint16List.fromList(script.codeUnits);
      final encoded = base64.encode(utf16.buffer.asUint8List());
      final result = await Process.run(sysTool('powershell'), [
        '-NoProfile',
        '-Command',
        "\$p = Start-Process '${sysTool('powershell')}' -Verb RunAs -Wait -PassThru -ArgumentList "
            "'-NoProfile -EncodedCommand $encoded'; exit \$p.ExitCode",
      ]);
      if (result.exitCode != 0) return 'Restart was cancelled or failed (exit code ${result.exitCode}).';
      if (!full) return null; // the engine's streams are unaffected
      await _restartEngine();
      return null;
    } finally {
      restartingThx = false;
      notifyListeners();
    }
  }

  static const _runKey = r'HKCU\Software\Microsoft\Windows\CurrentVersion\Run';

  /// Linux: the systemd user unit that starts the engine at login
  /// (packaging/linux/openthx-engine.service).
  static const systemdUnit = 'openthx-engine.service';

  /// macOS: the LaunchAgent that starts the engine at login.
  static const launchAgent = 'com.openthx.engine';
  static String get _launchAgentPlist => '${Platform.environment['HOME']}/Library/LaunchAgents/$launchAgent.plist';

  /// Whether the engine starts at logon (a per-user Run entry on Windows, an
  /// enabled systemd user unit on Linux, a LaunchAgent on macOS), so openTHX
  /// keeps processing without its window, as Razer's service does.
  Future<bool> startsWithWindows() async {
    if (Platform.isMacOS) return File(_launchAgentPlist).existsSync();
    if (Platform.isLinux) {
      try {
        final r = await Process.run(sysTool('systemctl'), ['--user', 'is-enabled', systemdUnit]);
        return r.exitCode == 0;
      } on ProcessException {
        return false;
      }
    }
    if (!Platform.isWindows) return false;
    final r = await Process.run(sysTool('reg'), ['query', _runKey, '/v', 'openTHX']);
    return r.exitCode == 0;
  }

  /// Applies now and does not touch the running engine: on both platforms
  /// the engine outlives this window, and the app reconnects to it; the
  /// setting only adds the engine to the login. "quit" is what stops it.
  Future<void> setStartWithWindows(bool on) async {
    final root = _findRoot();
    if (root == null) return;
    if (Platform.isLinux) {
      await _setSystemdUnit(root, on);
    } else if (Platform.isMacOS) {
      await _setLaunchAgent(root, on);
    } else if (Platform.isWindows) {
      if (on) {
        // The launcher starts the engine with no console window; without it
        // (an older build tree) the engine itself, which shows one.
        final launcher = '$root\\engine\\openthx-background.exe';
        final engine = File(launcher).existsSync() ? launcher : '$root\\engine\\openthx-engine.exe';
        final command = '"$engine" --profiles "$root\\profiles"';
        await Process.run(sysTool('reg'), ['add', _runKey, '/v', 'openTHX', '/t', 'REG_SZ', '/d', command, '/f']);
      } else {
        await Process.run(sysTool('reg'), ['delete', _runKey, '/v', 'openTHX', '/f']);
      }
    }
  }

  /// Writes ~/.config/systemd/user/openthx-engine.service for this install
  /// (packaging/linux/openthx-engine.service with this root's paths) and
  /// enables it for the next login, or disables it. The engine running now
  /// is left alone (setStartWithWindows tells it whom it belongs to).
  Future<void> _setSystemdUnit(String root, bool on) async {
    if (!on) {
      await Process.run(sysTool('systemctl'), ['--user', 'disable', systemdUnit]);
      return;
    }
    final wine = _wineEnvironment();
    // Unit-file values: no line breaks (a new directive), quotes and
    // backslashes escaped, % doubled (systemd's specifiers).
    String v(String s) => s.replaceAll(RegExp(r'[\r\n]'), '').replaceAll('\\', '\\\\').replaceAll('"', '\\"').replaceAll('%', '%%');
    final dir = Directory('${Platform.environment['HOME']}/.config/systemd/user')..createSync(recursive: true);
    File('${dir.path}/$systemdUnit').writeAsStringSync('''
[Unit]
Description=openTHX engine (THX Spatial Audio on PipeWire)
After=pipewire.service pipewire-pulse.service wireplumber.service
Wants=pipewire.service

[Service]
WorkingDirectory=${v(root)}
Environment="WINEPREFIX=${v(wine['WINEPREFIX']!)}" "WINEDEBUG=${v(wine['WINEDEBUG']!)}"
ExecStart="${v(_engineExe(root))}" --profiles "${v('$root/profiles')}"
Restart=on-failure
RestartSec=2

[Install]
WantedBy=default.target
''');
    await Process.run(sysTool('systemctl'), ['--user', 'daemon-reload']);
    await Process.run(sysTool('systemctl'), ['--user', 'enable', systemdUnit]);
  }

  /// Writes ~/Library/LaunchAgents/com.openthx.engine.plist for this install
  /// and loads it (it then also starts at every login), or unloads and
  /// removes it. Unloading stops the engine launchd started; the app starts
  /// one itself on the next connection attempt.
  Future<void> _setLaunchAgent(String root, bool on) async {
    final plist = File(_launchAgentPlist);
    if (!on) {
      await Process.run(sysTool('launchctl'), ['unload', '-w', plist.path]);
      if (plist.existsSync()) plist.deleteSync();
      return;
    }
    final wine = _wineEnvironment();
    String xml(String s) => s.replaceAll('&', '&amp;').replaceAll('<', '&lt;').replaceAll('>', '&gt;');
    plist.parent.createSync(recursive: true);
    plist.writeAsStringSync('''
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key>
	<string>$launchAgent</string>
	<key>ProgramArguments</key>
	<array>
		<string>${xml(_engineExe(root))}</string>
		<string>--profiles</string>
		<string>${xml('$root/profiles')}</string>
	</array>
	<key>WorkingDirectory</key>
	<string>${xml(root)}</string>
	<key>EnvironmentVariables</key>
	<dict>
		<key>WINEPREFIX</key>
		<string>${xml(wine['WINEPREFIX']!)}</string>
		<key>WINEDEBUG</key>
		<string>${xml(wine['WINEDEBUG']!)}</string>
		<key>PATH</key>
		<string>${xml(wine['PATH']!)}</string>
	</dict>
	<key>RunAtLoad</key>
	<true/>
	<key>KeepAlive</key>
	<dict>
		<key>SuccessfulExit</key>
		<false/>
	</dict>
	<key>StandardErrorPath</key>
	<string>${xml('${Platform.environment['HOME']}/Library/Logs/openthx-engine.log')}</string>
</dict>
</plist>
''');
    await Process.run(sysTool('launchctl'), ['unload', plist.path]); // an older copy, if loaded
    await Process.run(sysTool('launchctl'), ['load', '-w', plist.path]);
  }

  /// Set VB-Cable to 7.1 (8 channels, 24-bit, 7.1 speakers) with
  /// host/cable_channels.exe, then restart the engine on it. No admin needed.
  Future<String?> setUpCable71() async {
    final root = _findRoot();
    if (root == null || !Platform.isWindows) return 'openTHX files not found';
    final tool = '$root\\host\\cable_channels.exe';
    if (!File(tool).existsSync()) return 'host\\cable_channels.exe is missing';
    final r = await Process.run(tool, ['8', '24']);
    await _restartEngine();
    return r.exitCode == 0 ? null : 'Windows did not accept the 7.1 format (exit ${r.exitCode})';
  }

  /// Play to another device. The engine switches live and saves it for next
  /// time (profiles/output.txt).
  void setOutput(String device) => _send({'cmd': 'set_output', 'name': device});

  /// Start a fresh engine, e.g. after its files or devices were fixed.
  Future<void> restartEngine() => _restartEngine();

  Future<void> _restartEngine() async {
    restartingThx = true;
    try {
      _send({'cmd': 'quit'});
      await Future<void>.delayed(const Duration(milliseconds: 500));
      _process?.kill();
      _process = null;
      _socket?.destroy();
      _socket = null;
      _retry?.cancel();
      _attempts = 0; // launches a fresh engine
      connection = EngineConnection.starting;
      notifyListeners();
      await Future<void>.delayed(const Duration(seconds: 1));
      await _connect();
    } finally {
      restartingThx = false;
      notifyListeners();
    }
  }

  /// 'openthx' or 'bypass' make VB-Cable's input ("openTHX") Windows' output; 'thx' (Windows
  /// only) makes it Speakers (THX Spatial), so apps go through real THX.
  void setMode(String mode) => _send({'cmd': 'set_mode', 'mode': mode});

  bool _quitting = false;

  /// Stop the engine, so audio is no longer processed (the app quits next).
  Future<void> quitEngine() async {
    _quitting = true;
    _retry?.cancel();
    _send({'cmd': 'quit'});
    try {
      await _socket?.flush();
    } on SocketException {
      // already gone
    }
  }

  @override
  void dispose() {
    _retry?.cancel();
    _socket?.destroy();
    _process?.kill();
    super.dispose();
  }
}
