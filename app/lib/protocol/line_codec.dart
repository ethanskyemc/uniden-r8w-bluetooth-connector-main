/// Wire framing for the r8w: protocol, mirroring web/serial-panel.html's
/// proven patterns: newline-framed UTF-8 lines reassembled from arbitrary
/// notification chunks, `key=` responses routed by key, everything else
/// surfaced as device log.
library;

import 'dart:convert';
import 'dart:typed_data';

const String r8wPrefix = 'r8w:';

sealed class R8wLine {
  const R8wLine();

  static R8wLine parse(String raw) {
    if (raw.startsWith(r8wPrefix)) {
      final eq = raw.indexOf('=');
      if (eq > r8wPrefix.length) {
        final key = raw.substring(r8wPrefix.length, eq);
        final body = raw.substring(eq + 1);
        try {
          final json = jsonDecode(body);
          if (json is Map<String, dynamic>) return R8wResponse(key, json);
        } catch (_) {
          // fall through to log
        }
      }
    }
    return R8wLog(raw);
  }
}

class R8wResponse extends R8wLine {
  final String key;
  final Map<String, dynamic> json;
  const R8wResponse(this.key, this.json);
}

class R8wLog extends R8wLine {
  final String text;
  const R8wLog(this.text);
}

/// Accumulates raw transport bytes into newline-framed lines. '\r' is
/// stripped; the buffer is capped like the web page's (a runaway unframed
/// stream keeps only its tail).
class LineFramer {
  final _buffer = StringBuffer();
  final void Function(String line) onLine;

  LineFramer(this.onLine);

  void add(Uint8List chunk) {
    _buffer.write(utf8.decode(chunk, allowMalformed: true));
    var text = _buffer.toString();
    int index;
    while ((index = text.indexOf('\n')) >= 0) {
      final line = text.substring(0, index).replaceAll('\r', '');
      text = text.substring(index + 1);
      if (line.isNotEmpty) onLine(line);
    }
    _buffer.clear();
    if (text.length > 6000) text = text.substring(text.length - 2000);
    _buffer.write(text);
  }
}
