/// The transport seam: the real BLE link and the in-app simulator both
/// implement this, so every screen and test runs against either.
library;

import 'dart:typed_data';

enum TransportState { disconnected, connecting, bonding, connected }

abstract class Transport {
  Stream<TransportState> get states;

  /// Raw CMD-TX / EVT notification bytes, in arrival order. Chunk
  /// boundaries are arbitrary; the codec reassembles on newlines.
  Stream<Uint8List> get inbound;

  /// Largest single write (negotiated MTU minus the 3-byte ATT header).
  int get maxWriteLength;

  Future<void> connect();

  /// Writes bytes to CMD-RX, chunking and serializing internally.
  Future<void> write(Uint8List bytes);

  Future<void> disconnect();
}
