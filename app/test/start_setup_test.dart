import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:openthx/start_setup.dart';

void main() {
  group('startSetup', () {
    test('no marker yet is the first start', () {
      expect(startSetup(seen: null, version: '0.5.2'), StartSetup.firstStart);
      expect(startSetup(seen: null, version: null), StartSetup.firstStart);
    });

    test('a different version than last time is a new version', () {
      expect(startSetup(seen: '0.5.2\n', version: '0.5.3'), StartSetup.newVersion);
    });

    test('an empty marker from before version tracking counts as a new version', () {
      expect(startSetup(seen: '', version: '0.5.3'), StartSetup.newVersion);
    });

    test('the same version runs nothing', () {
      expect(startSetup(seen: '0.5.3\n', version: '0.5.3'), StartSetup.none);
    });

    test('an unknown version (build tree) never runs setup again', () {
      expect(startSetup(seen: '0.5.2', version: null), StartSetup.none);
    });
  });

  group('bundledVersion', () {
    late Directory tmp;
    setUp(() => tmp = Directory.systemTemp.createTempSync('openthx-version'));
    tearDown(() => tmp.deleteSync(recursive: true));

    String exeIn(String rel) {
      final f = File('${tmp.path}/$rel')..createSync(recursive: true);
      return f.path;
    }

    test('Windows: VERSION next to openthx.exe', () {
      final exe = exeIn('openTHX/openthx.exe');
      File('${tmp.path}/openTHX/VERSION').writeAsStringSync('0.5.3\n');
      expect(bundledVersion(exe), '0.5.3');
    });

    test('Linux: VERSION one folder up from app/openthx', () {
      final exe = exeIn('openthx/app/openthx');
      File('${tmp.path}/openthx/VERSION').writeAsStringSync('0.5.3');
      expect(bundledVersion(exe), '0.5.3');
    });

    test('macOS: VERSION in Contents/Resources', () {
      final exe = exeIn('openTHX.app/Contents/MacOS/openthx');
      File('${tmp.path}/openTHX.app/Contents/Resources/VERSION')
        ..createSync(recursive: true)
        ..writeAsStringSync('0.5.3\n');
      expect(bundledVersion(exe), '0.5.3');
    });

    test('no VERSION file (build tree) is null', () {
      expect(bundledVersion(exeIn('app/build/runner/openthx.exe')), isNull);
    });

    test('a VERSION file that is not a version is ignored', () {
      final exe = exeIn('x/openthx.exe');
      File('${tmp.path}/x/VERSION').writeAsStringSync('rm -rf /');
      expect(bundledVersion(exe), isNull);
    });
  });
}
