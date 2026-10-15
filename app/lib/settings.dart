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
  static const normOn = 8, normLevel = 9, vocalOn = 10, vocalLevel = 11;
  // EqualizerBand
  static const centerFreq = 1, gainDb = 2;
  // ChannelSettings / AudioChannel / SphericalCoord
  static const channel = 1, spherical = 2, channelGainDb = 8;
  static const azimuth = 1, range = 3;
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

/// The stream (app profile) and device settings the engine is using. Edits go
/// to `global_settings` in both, which is where the THX app's global EQ,
/// effects and calibration live.
class ThxSettings {
  ThxSettings(Uint8List stream, Uint8List device)
      : stream = Pb.parse(stream),
        device = Pb.parse(device);

  final Pb stream;
  final Pb device;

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
        Effect.vocal => (F.vocalOn, F.vocalLevel),
      };

  bool effectOn(Effect e) => _primary.boolean(_tags(e).$1) ?? false;

  /// Level 0..1 (the app shows 0..100).
  double effectLevel(Effect e) => _primary.float(_tags(e).$2) ?? 0.55;

  void setEffect(Effect e, {bool? on, double? level}) {
    final (onTag, levelTag) = _tags(e);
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

  /// Distance of every speaker (the THX app's single distance slider).
  void setDistance(double range) {
    for (final g in _globals) {
      for (final c in g.msg(F.channelSettings)?.msgs(F.channel) ?? const <Pb>[]) {
        c.ensure(F.spherical).setFloat(F.range, range);
      }
    }
  }

  Uint8List streamBytes() => stream.toBytes();
  Uint8List deviceBytes() => device.toBytes();
}
