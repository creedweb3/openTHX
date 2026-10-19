import 'dart:typed_data';

import 'pb.dart';

/// Field numbers from dysonics.protobufs.apo.razer.pid22AD.headphones
/// (research/hp_22AD.proto).
abstract final class F {
  // Settings
  static const globalSettings = 8;
  // GlobalSettings
  static const eqEnabled = 1, eqBand = 2, channelSettings = 3;
  static const bassOn = 4, bassLevel = 5, trebleOn = 6, trebleLevel = 7;
  static const normOn = 8, normLevel = 9;
  // CommSettings: Vocal Clarity. THX copies it onto every stream, overriding
  // the per-app value, and Razer's knob writes it here.
  static const voiceClarityOn = 2, voiceClarityLevel = 3;
  // EqualizerBand
  static const centerFreq = 1, gainDb = 2;
  // ChannelSettings / AudioChannel / SphericalCoord
  static const channel = 1, spherical = 2, channelGainDb = 8;
  static const azimuth = 1, elevation = 2, range = 3;
}

/// Razer's calibration (from its web app): THX channel order, default
/// placement, and the azimuth sector each speaker can be dragged within.
abstract final class Calibration {
  static const names = ['Front left', 'Front right', 'Center', 'Subwoofer', 'Side left', 'Side right', 'Rear left', 'Rear right'];
  static const short = ['FL', 'FR', 'C', 'SUB', 'SL', 'SR', 'RL', 'RR'];
  static const defaultAzimuth = [-30.0, 30.0, 0.0, 0.0, -90.0, 90.0, -150.0, 150.0];
  static const defaultRange = 0.53;
  static const minGainDb = -6.0, maxGainDb = 12.0;

  /// Azimuth limits per channel (Razer's ring sectors shifted by 90 degrees).
  static const sectors = [(-60.0, -15.0), (15.0, 60.0), (-15.0, 15.0), (0.0, 0.0), (-120.0, -60.0), (60.0, 120.0), (-180.0, -120.0), (120.0, 180.0)];
}

const bandCenters = [37.0, 64.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0];
const bandLabels = ['31', '63', '125', '250', '500', '1k', '2k', '4k', '8k', '16k'];

/// The THX app's built-in EQ presets (from its web app, research/presets/eq_presets.json).
const Map<String, List<double>> eqPresets = {
  'Default': [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
  'Game': [3.0, 4.0, 5.0, 0.0, 0.0, 0.0, 4.0, 3.0, 4.0, 2.0],
  'Movie': [3.0, 3.0, 3.0, 1.0, 4.0, 3.0, 3.0, 1.0, 3.0, 3.0],
  'Music': [4.0, 4.0, 4.0, 0.0, 0.0, 1.0, 2.0, 3.0, 4.0, 0.0],
};

enum Effect { bass, normalization, vocal }

class Speaker {
  Speaker(this.channel, this.azimuth, this.range, this.gainDb);

  final int channel;
  final double azimuth;
  final double range;
  final double gainDb;
}

/// The stream (app profile), device and comm settings the engine is using.
/// EQ, bass, normalization and calibration go to `global_settings` in the
/// stream and device settings; Vocal Clarity goes to the comm settings.
class ThxSettings {
  ThxSettings(Uint8List stream, Uint8List device, [Uint8List? comm])
      : stream = Pb.parse(stream),
        device = Pb.parse(device),
        comm = Pb.parse(comm ?? Uint8List(0));

  final Pb stream;
  final Pb device;
  final Pb comm;

  Iterable<Pb> get _globals sync* {
    yield stream.ensure(F.globalSettings);
    if (device.fields.isNotEmpty) yield device.ensure(F.globalSettings);
  }

  Pb get _primary => stream.msg(F.globalSettings) ?? device.ensure(F.globalSettings);

  List<double> get eq {
    final bands = _primary.msgs(F.eqBand);
    return [for (var i = 0; i < 10; i++) i < bands.length ? (bands[i].float(F.gainDb) ?? 0) : 0];
  }

  void setEq(List<double> gains) {
    for (final g in _globals) {
      g.setBool(F.eqEnabled, true);
      g.setMsgs(F.eqBand, [
        for (var i = 0; i < 10; i++)
          Pb()
            ..setFloat(F.centerFreq, bandCenters[i])
            ..setFloat(F.gainDb, gains[i]),
      ]);
    }
  }

  static (int, int) _tags(Effect e) => switch (e) {
        Effect.bass => (F.bassOn, F.bassLevel),
        Effect.normalization => (F.normOn, F.normLevel),
        Effect.vocal => (F.voiceClarityOn, F.voiceClarityLevel),
      };

  Pb _source(Effect e) => e == Effect.vocal ? comm : _primary;

  bool effectOn(Effect e) => _source(e).boolean(_tags(e).$1) ?? false;

  /// Level 0..1 (the app shows 0..100).
  double effectLevel(Effect e) => _source(e).float(_tags(e).$2) ?? 0.55;

  void setEffect(Effect e, {bool? on, double? level}) {
    final (onTag, levelTag) = _tags(e);
    if (e == Effect.vocal) {
      comm.setBool(1, true);  // enabled, as Razer writes it
      if (on != null) comm.setBool(onTag, on);
      if (level != null) comm.setFloat(levelTag, level);
      return;
    }
    for (final g in _globals) {
      if (on != null) g.setBool(onTag, on);
      if (level != null) g.setFloat(levelTag, level);
    }
  }

  List<Speaker> get speakers {
    final chans = _primary.msg(F.channelSettings)?.msgs(F.channel) ?? const [];
    return [
      for (var i = 0; i < chans.length; i++)
        Speaker(i, chans[i].msg(F.spherical)?.float(F.azimuth) ?? 0, chans[i].msg(F.spherical)?.float(F.range) ?? 0.53,
            chans[i].float(F.channelGainDb) ?? 0),
    ];
  }

  void setSpeakerGain(int index, double db) {
    for (final g in _globals) {
      final chans = g.msg(F.channelSettings)?.msgs(F.channel);
      if (chans != null && index < chans.length) chans[index].setFloat(F.channelGainDb, db);
    }
  }

  Iterable<Pb> _channels(int index) sync* {
    for (final g in _globals) {
      final chans = g.msg(F.channelSettings)?.msgs(F.channel);
      if (chans != null && index < chans.length) yield chans[index];
    }
  }

  /// Razer limits a speaker's angle to its sector.
  void setSpeakerAzimuth(int index, double degrees) {
    final (lo, hi) = Calibration.sectors[index.clamp(0, 7)];
    for (final c in _channels(index)) {
      c.ensure(F.spherical).setFloat(F.azimuth, degrees.clamp(lo, hi));
    }
  }

  /// One speaker's distance, 0..1 (Razer sends 0 as 0.0001).
  void setSpeakerRange(int index, double range) {
    for (final c in _channels(index)) {
      c.ensure(F.spherical).setFloat(F.range, range <= 0 ? 0.0001 : range.clamp(0, 1));
    }
  }

  /// Razer's RESET: default angles, distance 53, volume 0 dB.
  void resetCalibration() {
    for (var i = 0; i < 8; i++) {
      for (final c in _channels(i)) {
        c.ensure(F.spherical)
          ..setFloat(F.azimuth, Calibration.defaultAzimuth[i])
          ..setFloat(F.elevation, 0)
          ..setFloat(F.range, Calibration.defaultRange);
        c.setFloat(F.channelGainDb, 0);
      }
    }
  }

  /// Distance of every speaker (the THX app's single distance slider).
  /// 0 is sent as 0.0001, as Razer does: a range of exactly 0 silences THX
  /// for good (engine/test_live_edit.cpp, RANGE=0).
  void setDistance(double range) {
    for (final g in _globals) {
      for (final c in g.msg(F.channelSettings)?.msgs(F.channel) ?? const <Pb>[]) {
        c.ensure(F.spherical).setFloat(F.range, range <= 0 ? 0.0001 : range.clamp(0, 1));
      }
    }
  }

  Uint8List streamBytes() => stream.toBytes();
  Uint8List deviceBytes() => device.toBytes();
  Uint8List commBytes() => comm.toBytes();
}
