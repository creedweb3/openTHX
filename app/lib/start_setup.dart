import 'dart:io';

/// Why the app runs setup when it starts.
enum StartSetup {
  /// Nothing: setup ran for this version already (or the version is unknown).
  none,

  /// The first start on this account: setup asks before it changes anything.
  firstStart,

  /// A new version replaced the old one (a dmg dragged over it, a newer
  /// tarball or package): setup runs once more, so the engine restarts on the
  /// new files.
  newVersion,
}

/// [seen] is the version the setup marker holds (null when there is none);
/// [version] is the one this app ships with (null in a build tree).
StartSetup startSetup({required String? seen, required String? version}) {
  if (seen == null) return StartSetup.firstStart;
  if (version != null && seen.trim() != version) return StartSetup.newVersion;
  return StartSetup.none;
}

final _versionPattern = RegExp(r'^[0-9]+(\.[0-9]+)*$');

/// The VERSION file the packages ship (make_zip.ps1, make_tarball.sh,
/// make_dmg.sh), found from the app's executable [exe]: next to it (Windows),
/// one folder up (Linux: `<root>/app/openthx`) or in the bundle's Resources
/// (macOS: Contents/MacOS/openthx). Null when there is none or it is not a
/// version.
String? bundledVersion(String exe) {
  final dir = File(exe).parent;
  final sep = Platform.pathSeparator;
  for (final f in [
    '${dir.path}${sep}VERSION',
    '${dir.parent.path}${sep}VERSION',
    '${dir.parent.path}${sep}Resources${sep}VERSION',
  ]) {
    try {
      final v = File(f).readAsStringSync().trim();
      if (_versionPattern.hasMatch(v)) return v;
    } on FileSystemException {
      // Not in this layout: try the next.
    }
  }
  return null;
}
