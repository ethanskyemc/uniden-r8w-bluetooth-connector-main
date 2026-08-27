import 'dart:convert';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:r8w_panel/protocol/line_codec.dart';

Uint8List bytes(String s) => Uint8List.fromList(utf8.encode(s));

void main() {
  test('reassembles lines split at every awkward boundary', () {
    const whole = 'r8w:pong={"proto":2}\nr8w:link={"mode":"normal"}\n';
    for (var i = 1; i < whole.length - 1; i++) {
      final lines = <String>[];
      final framer = LineFramer(lines.add);
      framer.add(bytes(whole.substring(0, i)));
      framer.add(bytes(whole.substring(i)));
      expect(lines, [
        'r8w:pong={"proto":2}',
        'r8w:link={"mode":"normal"}',
      ], reason: 'split at $i');
    }
  });

  test('strips CR and skips empty lines', () {
    final lines = <String>[];
    LineFramer(lines.add).add(bytes('r8w:x={"a":1}\r\n\r\n\nlog line\r\n'));
    expect(lines, ['r8w:x={"a":1}', 'log line']);
  });

  test('routes keyed responses vs log lines', () {
    final response = R8wLine.parse('r8w:set-ack={"ok":true,"key":"bob_ms"}');
    expect(response, isA<R8wResponse>());
    expect((response as R8wResponse).key, 'set-ack');
    expect(response.json['ok'], true);

    expect(R8wLine.parse('SEEN name=R8W addr=aa rssi=-60'), isA<R8wLog>());
    expect(R8wLine.parse('r8w:broken={oops'), isA<R8wLog>());
    expect(R8wLine.parse('r8w:err={"error":"unknown command"}'),
        isA<R8wResponse>());
  });

  test('caps a runaway unframed buffer keeping the tail', () {
    final lines = <String>[];
    final framer = LineFramer(lines.add);
    framer.add(bytes('x' * 7000));
    framer.add(bytes('tail\n'));
    expect(lines.single.length, lessThan(3000));
    expect(lines.single, endsWith('tail'));
  });
}
