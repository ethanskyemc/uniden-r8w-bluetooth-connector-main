/// The real BLE link via flutter_blue_plus. UUIDs and framing match
/// arduino/r8w_status_monitor/ble_panel.cpp; bonding is triggered by the
/// firmware's encrypted CMD-RX (iOS pops the system prompt on the first
/// write; Android is asked to bond explicitly for a deterministic prompt).
library;

import 'dart:async';
import 'dart:io' show Platform;
import 'dart:typed_data';

import 'package:flutter_blue_plus/flutter_blue_plus.dart';

import 'transport.dart';

class BleIds {
  static final service = Guid('c0de0001-8f7a-4a2b-b1c9-2a58e1f0d8c3');
  static final cmdRx = Guid('c0de0002-8f7a-4a2b-b1c9-2a58e1f0d8c3');
  static final cmdTx = Guid('c0de0003-8f7a-4a2b-b1c9-2a58e1f0d8c3');
  static final evt = Guid('c0de0004-8f7a-4a2b-b1c9-2a58e1f0d8c3');
  static const advertisedName = 'R8W Monitor';
}

class BleTransport implements Transport {
  final BluetoothDevice device;

  /// Set when the user is re-pairing after the panel's window was reopened:
  /// the phone's stale bond is dropped so both sides derive fresh keys.
  final bool _forgetBondFirst;

  final _states = StreamController<TransportState>.broadcast();
  final _inbound = StreamController<Uint8List>.broadcast();
  final _subscriptions = <StreamSubscription>[];
  BluetoothCharacteristic? _cmdRx;
  Future<void> _writeQueue = Future.value();
  int _mtu = 23;

  BleTransport(this.device, {bool forgetBondFirst = false})
      : _forgetBondFirst = forgetBondFirst;

  @override
  Stream<TransportState> get states => _states.stream;
  @override
  Stream<Uint8List> get inbound => _inbound.stream;
  @override
  int get maxWriteLength => _mtu - 3;

  @override
  Future<void> connect() async {
    _states.add(TransportState.connecting);
    // connectionState replays the CURRENT value to a new listener, which is
    // `disconnected` for a device we are only now connecting to. Forwarding
    // that stale first value would report the link lost mid-connect, so only
    // report drops once we have actually seen it up.
    var everConnected = false;
    _subscriptions.add(device.connectionState.listen((s) {
      if (s == BluetoothConnectionState.connected) {
        everConnected = true;
      } else if (s == BluetoothConnectionState.disconnected && everConnected) {
        _states.add(TransportState.disconnected);
      }
    }));
    await device.connect(timeout: const Duration(seconds: 15));
    if (Platform.isAndroid) {
      _mtu = await device.requestMtu(512);
      // Deterministic pairing prompt instead of one mid-operation. A bond
      // the phone still holds after the panel forgot its side (the
      // re-pairing window deletes it) would encrypt with a key the unit no
      // longer has, so drop ours first and bond fresh.
      _states.add(TransportState.bonding);
      if (await device.bondState.first == BluetoothBondState.bonded) {
        if (_forgetBondFirst) {
          await device.removeBond();
          await device.createBond();
        }
      } else {
        await device.createBond();
      }
    } else {
      _mtu = device.mtuNow;
    }

    final services = await device.discoverServices();
    final panel = services.firstWhere((s) => s.serviceUuid == BleIds.service,
        orElse: () => throw StateError('panel service missing'));
    BluetoothCharacteristic byId(Guid id) =>
        panel.characteristics.firstWhere((c) => c.characteristicUuid == id,
            orElse: () => throw StateError('characteristic $id missing'));
    _cmdRx = byId(BleIds.cmdRx);
    final cmdTx = byId(BleIds.cmdTx);
    final evt = byId(BleIds.evt);

    for (final characteristic in [cmdTx, evt]) {
      await characteristic.setNotifyValue(true);
      _subscriptions.add(characteristic.onValueReceived.listen((value) {
        if (!_inbound.isClosed) _inbound.add(Uint8List.fromList(value));
      }));
    }
    _states.add(TransportState.connected);
  }

  @override
  Future<void> write(Uint8List bytes) {
    // Serialized and chunked: NimBLE buffers, the app never interleaves.
    //
    // With response, deliberately: CMD-RX requires encryption, and a
    // write-without-response carries no ATT status, so the "insufficient
    // authentication" that is supposed to kick off pairing is invisible —
    // on iOS the very first command would be dropped on the floor and the
    // pairing prompt would never appear. The ack per chunk also gives us
    // flow control we would otherwise have to invent.
    final done = _writeQueue.then((_) async {
      final rx = _cmdRx;
      if (rx == null) throw StateError('not connected');
      for (var offset = 0; offset < bytes.length; offset += maxWriteLength) {
        final end = (offset + maxWriteLength).clamp(0, bytes.length);
        await rx.write(bytes.sublist(offset, end));
      }
    });
    _writeQueue = done.catchError((_) {});
    return done;
  }

  @override
  Future<void> disconnect() async {
    for (final s in _subscriptions) {
      await s.cancel();
    }
    _subscriptions.clear();
    _cmdRx = null;
    try {
      await device.disconnect();
    } finally {
      _states.add(TransportState.disconnected);
    }
  }
}
