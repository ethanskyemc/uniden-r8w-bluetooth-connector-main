/// Talks to an installed WzSabre / SABRE Plus plugin over the SABRE
/// broadcast protocol. Android only — the live-map HTTP scrape is 403 now,
/// and these plugins already speak Waze's working mobile RT session.
library;

import 'package:flutter/services.dart';

import 'waze_models.dart';

const _channel = MethodChannel('dev.sully.r8w_panel/sabre');

Future<String> fetchSabreAlerts(GeoFix here) async {
  final body = await _channel.invokeMethod<String>('fetch', {
    'lat': here.latitude,
    'lon': here.longitude,
    'radius_m': kWazeMaxRangeKm * 1000,
  });
  if (body == null || body.isEmpty) {
    throw StateError('WzSabre returned an empty reply');
  }
  return body;
}
