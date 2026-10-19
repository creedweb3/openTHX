import 'dart:typed_data';

/// Minimal protobuf wire-format message: enough to read and edit THX
/// Settings without generated code. Unknown fields are kept as they are.
class Pb {
  Pb([List<PbField>? fields]) : fields = fields ?? [];

  final List<PbField> fields;

  /// Parses `bytes`, stopping at the first malformed field. THX's settings
  /// buffers carry leftover memory after the message, which this drops.
  factory Pb.parse(List<int> bytes) {
    final out = <PbField>[];
    var i = 0;
    while (i < bytes.length) {
      final start = i;
      final (key, afterKey) = _varint(bytes, i);
      if (afterKey < 0) break;
      final tag = key >> 3, wire = key & 7;
      if (tag <= 0 || tag >= 1 << 29) break; // protobuf tags are 1..2^29-1
      i = afterKey;
      switch (wire) {
        case 0:
          final (v, next) = _varint(bytes, i);
          if (next < 0) return Pb(out);
          out.add(PbField(tag, 0, v));
          i = next;
        case 1:
          if (i + 8 > bytes.length) return Pb(out);
          out.add(PbField(tag, 1, Uint8List.fromList(bytes.sublist(i, i + 8))));
          i += 8;
        case 2:
          final (len, next) = _varint(bytes, i);
          if (next < 0 || len < 0 || len > bytes.length - next) return Pb(out);
          out.add(PbField(tag, 2, Uint8List.fromList(bytes.sublist(next, next + len))));
          i = next + len;
        case 5:
          if (i + 4 > bytes.length) return Pb(out);
          out.add(PbField(tag, 5, Uint8List.fromList(bytes.sublist(i, i + 4))));
          i += 4;
        default:
          i = start;
          return Pb(out);
      }
    }
    return Pb(out);
  }

  static (int, int) _varint(List<int> b, int i) {
    var shift = 0, value = 0;
    while (i < b.length && shift < 64) {
      final byte = b[i++];
      value |= (byte & 0x7F) << shift;
      if (byte & 0x80 == 0) return (value, i);
      shift += 7;
    }
    return (0, -1);
  }

  Uint8List toBytes() {
    final out = BytesBuilder();
    void varint(int v) {
      // Unsigned: a 64-bit value read back as a negative int is written as it came.
      while ((v & ~0x7F) != 0) {
        out.addByte((v & 0x7F) | 0x80);
        v = v >>> 7;
      }
      out.addByte(v);
    }

    for (final f in fields) {
      varint(f.tag << 3 | f.wire);
      switch (f.wire) {
        case 0:
          varint(f.value as int);
        case 2:
          final bytes = f.value is Pb ? (f.value as Pb).toBytes() : f.value as Uint8List;
          varint(bytes.length);
          out.add(bytes);
        default:
          out.add(f.value as Uint8List);
      }
    }
    return out.toBytes();
  }

  PbField? _first(int tag) {
    for (final f in fields) {
      if (f.tag == tag) return f;
    }
    return null;
  }

  void _put(PbField field) {
    final i = fields.indexWhere((f) => f.tag == field.tag);
    if (i < 0) {
      fields.add(field);
    } else {
      fields[i] = field;
    }
  }

  double? float(int tag) {
    final f = _first(tag);
    if (f == null || f.wire != 5) return null;
    return ByteData.sublistView(f.value as Uint8List).getFloat32(0, Endian.little);
  }

  void setFloat(int tag, double v) {
    final b = ByteData(4)..setFloat32(0, v, Endian.little);
    _put(PbField(tag, 5, b.buffer.asUint8List()));
  }

  bool? boolean(int tag) {
    final f = _first(tag);
    if (f == null || f.wire != 0) return null;
    return (f.value as int) != 0;
  }

  void setBool(int tag, bool v) => _put(PbField(tag, 0, v ? 1 : 0));

  /// Sub-message `tag`, parsed in place so edits are written back.
  Pb? msg(int tag) {
    final f = _first(tag);
    if (f == null || f.wire != 2) return null;
    if (f.value is! Pb) f.value = Pb.parse(f.value as Uint8List);
    return f.value as Pb;
  }

  /// Sub-message `tag`, created when missing.
  Pb ensure(int tag) {
    final existing = msg(tag);
    if (existing != null) return existing;
    final m = Pb();
    fields.add(PbField(tag, 2, m));
    return m;
  }

  List<Pb> msgs(int tag) => [
        for (final f in fields)
          if (f.tag == tag && f.wire == 2) (f.value is Pb ? f.value as Pb : f.value = Pb.parse(f.value as Uint8List)),
      ];

  void setMsgs(int tag, List<Pb> items) {
    final at = fields.indexWhere((f) => f.tag == tag);
    fields.removeWhere((f) => f.tag == tag);
    final insert = at < 0 ? fields.length : at.clamp(0, fields.length);
    fields.insertAll(insert, [for (final m in items) PbField(tag, 2, m)]);
  }
}

class PbField {
  PbField(this.tag, this.wire, this.value);

  final int tag;
  final int wire;

  /// int (varint), Uint8List (fixed or raw bytes) or Pb (parsed sub-message).
  Object value;
}
