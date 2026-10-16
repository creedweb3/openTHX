import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:openthx/engine.dart';
import 'package:openthx/eq_profiles.dart';
import 'package:openthx/main.dart';
import 'package:openthx/pb.dart';
import 'package:openthx/rice.dart';
import 'package:openthx/settings.dart';

void main() {
  test('vocal clarity is stored in the comm settings, as Razer does', () {
    final s = ThxSettings(Uint8List(0), Uint8List(0), Uint8List.fromList([8, 1]));
    s.setEffect(Effect.vocal, on: true, level: 0.5);
    final comm = Pb.parse(s.commBytes());
    expect(comm.boolean(F.voiceClarityOn), isTrue);
    expect(comm.float(F.voiceClarityLevel), 0.5);
    expect(s.effectOn(Effect.vocal), isTrue);
    expect(s.stream.msg(F.globalSettings), isNull);
  });

  test('calibration follows Razer: sectors, reset, per-speaker distance', () {
    final s = ThxSettings(File('../profiles/device.pb').readAsBytesSync(), Uint8List(0));
    s.setSpeakerAzimuth(0, -100); // front left is limited to -60..-15
    expect(s.speakers[0].azimuth, -60);
    s.setSpeakerRange(4, 0);
    expect(s.speakers[4].range, closeTo(0.0001, 1e-7));
    s.setSpeakerGain(2, 5);
    s.resetCalibration();
    expect(s.speakers.map((x) => x.azimuth).toList(), Calibration.defaultAzimuth);
    expect(s.speakers.every((x) => (x.range - 0.53).abs() < 1e-6 && x.gainDb == 0), isTrue);
  });

  test('status carries per-app sound modes', () {
    final st = EngineStatus.fromJson({
      'settings_version': 3,
      'apps': [
        {'name': 'TIDALPlayer.exe', 'mode': 'spatial', 'game': '', 'modes': ['stereo', 'spatial']},
        {'name': 'RDR2.exe', 'mode': 'IMM', 'game': 'Red Dead Redemption 2', 'modes': ['stereo', 'spatial', 'IMM']},
      ],
    });
    expect(st.settingsVersion, 3);
    expect(st.apps.map((a) => a.name), ['TIDALPlayer.exe', 'RDR2.exe']);
    expect(st.apps[1].mode, 'IMM');
    expect(st.apps[1].modes, ['stereo', 'spatial', 'IMM']);
    expect(modeLabel(st.apps[1].mode), 'env');
  });

  test('profile file names become display names', () {
    final valorant = ProfileName.parse('Valorant_COM');
    expect(valorant.title, 'Valorant');
    expect(valorant.mode, 'Competitive');
    expect(ProfileName.parse('RedDeadRedemption_IMM').title, 'Red Dead Redemption 2');
    expect(ProfileName.parse('MonsterHunterWorld_COM').title, 'Monster Hunter World');
    expect(ProfileName.parse('eldenRing_IMM').title, 'Elden Ring');
    expect(ProfileName.parse('spotify').mode, isNull);
  });

  group('EQ profiles follow Razer', () {
    test('first-run list: built-ins with 55/off effects, then a flat Custom 1', () {
      final st = EqProfileStore.defaults();
      expect(st.profiles.map((p) => p.name), ['Default', 'Game', 'Movie', 'Music', 'Custom 1']);
      expect(st.profiles.take(4).every((p) => p.builtIn), isTrue);
      expect(st.profiles[1].bands, [3, 4, 5, 0, 0, 0, 4, 3, 4, 2]);
      for (final p in st.profiles) {
        expect(p.effects.values.every((v) => v.value == 55 && !v.on), isTrue);
      }
      expect(st.current.name, 'Default');
    });

    test('new profiles take the lowest free Custom N and are selected', () {
      final st = EqProfileStore.defaults();
      st.add();
      st.add();
      expect(st.profiles.map((p) => p.name).skip(4), ['Custom 1', 'Custom 2', 'Custom 3']);
      st.select(5); // Custom 2
      expect(st.delete(), isTrue);
      expect(st.current.name, 'Custom 1', reason: 'delete selects the profile above');
      final p = st.add();
      expect(p.name, 'Custom 2');
      expect(st.current, same(p));
      expect(p.bands, List.filled(10, 0));
    });

    test('rename: custom only, trimmed, max 25 characters, unique, not empty', () {
      final st = EqProfileStore.defaults();
      expect(st.rename('Mine'), isFalse, reason: 'built-ins cannot be renamed');
      st.select(4);
      expect(st.rename('  Late night  '), isTrue);
      expect(st.current.name, 'Late night');
      expect(st.rename('Game'), isFalse);
      expect(st.rename('   '), isFalse);
      expect(st.current.name, 'Late night');
      expect(st.rename('A' * 30), isTrue);
      expect(st.current.name.length, 25);
    });

    test('built-ins cannot be deleted; move swaps with a neighbour', () {
      final st = EqProfileStore.defaults();
      st.select(1);
      expect(st.delete(), isFalse);
      expect(st.move(-1), isTrue);
      expect(st.profiles.map((p) => p.name).take(2), ['Game', 'Default']);
      expect(st.selected, 0);
      expect(st.move(-1), isFalse);
      st.select(4);
      expect(st.move(1), isFalse);
    });

    test('editing a built-in curve forks Custom N; knobs edit in place', () {
      final st = EqProfileStore.defaults();
      st.select(1); // Game
      st.setEffect(Effect.bass, const EffectValue(80, true));
      expect(st.profiles[1].effects[Effect.bass]!.value, 80, reason: 'Razer saves knob changes into the built-in');
      expect(st.setBands([3, 4, 5, 0, 0, 0, 4, 3, 4, 9]), isTrue);
      expect(st.current.name, 'Custom 2');
      expect(st.current.bands.last, 9);
      expect(st.current.effects[Effect.bass]!.value, 55, reason: 'the fork starts with default effects');
      expect(st.profiles[1].bands.last, 2, reason: 'the built-in keeps its curve');
      expect(st.setBands(List.filled(10, 20)), isFalse);
      expect(st.current.bands, List.filled(10, 12), reason: 'bands are limited to -12..+12');
      st.setEffect(Effect.vocal, const EffectValue(3, false));
      expect(st.current.effects[Effect.vocal]!.value, 10, reason: 'knobs are 10..100');
    });

    test('saved list keeps order, names, values and selection', () {
      final dir = Directory.systemTemp.createTempSync('openthx_eq');
      try {
        final file = File('${dir.path}${Platform.pathSeparator}profiles${Platform.pathSeparator}eq_profiles.json');
        expect(EqProfileStore.load(file).profiles.length, 5, reason: 'missing file gives the defaults');
        final st = EqProfileStore.defaults()..add();
        st.rename('Night');
        st.setEffect(Effect.normalization, const EffectValue(70, true));
        st.move(-1);
        st.save(file);
        final again = EqProfileStore.load(file);
        expect(again.profiles.map((p) => p.name), ['Default', 'Game', 'Movie', 'Music', 'Night', 'Custom 1']);
        expect(again.selected, 4);
        expect(again.current.effects[Effect.normalization]!.value, 70);
        expect(again.current.effects[Effect.normalization]!.on, isTrue);
        expect(again.profiles.take(4).every((p) => p.builtIn), isTrue);
      } finally {
        dir.deleteSync(recursive: true);
      }
    });

    test('applying a built-in sets the bands and resets the three effects to 55 off', () {
      final s = ThxSettings(File('../profiles/spotify.pb').readAsBytesSync(), File('../profiles/device.pb').readAsBytesSync());
      s.setEffect(Effect.bass, on: true, level: 0.9);
      s.setEffect(Effect.vocal, on: true, level: 0.2);
      EqProfileStore.defaults().profiles[3].applyTo(s); // Music
      expect(s.eq, eqPresets['Music']);
      for (final e in Effect.values) {
        expect(s.effectOn(e), isFalse);
        expect(s.effectLevel(e), closeTo(0.55, 1e-6));
      }
    });
  });

  test('settings round-trip byte for byte and edits read back', () {
    final stream = File('../profiles/spotify.pb').readAsBytesSync();
    final device = File('../profiles/device.pb').readAsBytesSync();
    expect(Pb.parse(stream).toBytes(), stream, reason: 'unedited stream must re-encode identically');
    expect(Pb.parse(device).toBytes(), device, reason: 'unedited device must re-encode identically');

    final s = ThxSettings(stream, device);
    expect(s.eq.length, 10);
    s.setEq(eqPresets['Music']!);
    s.setEffect(Effect.bass, on: true, level: 0.4);
    s.setDistance(0.6);
    final again = ThxSettings(s.streamBytes(), s.deviceBytes());
    expect(again.eq, eqPresets['Music']);
    expect(again.effectOn(Effect.bass), isTrue);
    expect(again.effectLevel(Effect.bass), closeTo(0.4, 1e-6));
    expect(again.speakers.every((sp) => (sp.range - 0.6).abs() < 1e-6), isTrue);
  });

  test('wallust colours parse; incomplete files fall back', () {
    final p = RicePalette.fromJson({'background': '#101010', 'foreground': '#eeeeee', 'accent': '#4aa8ff', 'warn': '#e0303a'})!;
    expect(p.accent.toARGB32(), 0xFF4AA8FF);
    expect(p.bg.toARGB32(), 0xFF101010);
    expect(RicePalette.fromJson({'background': '#101010', 'foreground': '#eeeeee'}), isNull);
    expect(RicePalette.fromJson({'background': '#101010', 'foreground': '#eeeeee', 'accent': 'blue'}), isNull);
    expect(RicePalette.fromJson({'background': '#101010', 'foreground': '#eeeeee', 'accent': '#ffffff'})!.warn, RicePalette.ichigo.warn);
  });
}
