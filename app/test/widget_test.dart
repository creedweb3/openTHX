import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:openthx/engine.dart';
import 'package:openthx/main.dart';
import 'package:openthx/pb.dart';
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
    expect(AppsPage.modeLabels[st.apps[1].mode], 'THX Environmental Mode');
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
}
