/// Fetches nearby crowd-sourced alerts for the HUD strip.
///
/// On Android the first path is an installed **WzSabre** (or SABRE Plus)
/// plugin over the SABRE broadcast protocol — the same source Highway
/// Radar uses, and the one that still works now that Waze's live-map
/// HTTP feed returns 403. Tests inject [get] and skip SABRE entirely.
library;

import 'dart:convert';
import 'dart:io';
import 'dart:math' as math;

import 'package:flutter/foundation.dart' show kIsWeb;

import 'sabre_client.dart';
import 'waze_models.dart';

typedef WazeHttpGet = Future<String> Function(Uri uri);

class WazeFeed {
  final WazeHttpGet get;
  final bool _httpOnly;

  WazeFeed({WazeHttpGet? get})
      : get = get ?? wazeHttpGet,
        _httpOnly = get != null;

  /// ~2 mile box: enough for a useful HUD, small enough to stay polite.
  static ({double top, double bottom, double left, double right}) boxAround(
      GeoFix here,
      {double km = 3.2}) {
    final dLat = km / 111.32;
    final cosLat = math.cos(here.latitude * math.pi / 180.0).abs();
    final dLon = km / (111.32 * (cosLat < 0.2 ? 0.2 : cosLat));
    return (
      top: here.latitude + dLat,
      bottom: here.latitude - dLat,
      left: here.longitude - dLon,
      right: here.longitude + dLon,
    );
  }

  static String envFor(GeoFix here) => here.isNorthAmerica ? 'na' : 'row';

  Uri liveMapUri(GeoFix here) {
    final box = boxAround(here);
    return Uri.https('www.waze.com', '/live-map/api/georss', {
      'top': box.top.toStringAsFixed(5),
      'bottom': box.bottom.toStringAsFixed(5),
      'left': box.left.toStringAsFixed(5),
      'right': box.right.toStringAsFixed(5),
      'env': envFor(here),
      'types': 'alerts',
    });
  }

  Uri rtserverUri(GeoFix here) {
    final box = boxAround(here);
    final path = here.isNorthAmerica
        ? '/rtserver/web/TGeoRSS'
        : '/row-rtserver/web/TGeoRSS';
    return Uri.https('www.waze.com', path, {
      'top': box.top.toStringAsFixed(5),
      'bottom': box.bottom.toStringAsFixed(5),
      'left': box.left.toStringAsFixed(5),
      'right': box.right.toStringAsFixed(5),
    });
  }

  Future<List<WazeAlert>> fetch(GeoFix here) async {
    Object? sabreError;
    if (!_httpOnly && !kIsWeb && Platform.isAndroid) {
      try {
        return parseSabreAlerts(await fetchSabreAlerts(here));
      } catch (error) {
        sabreError = error;
      }
    }
    try {
      return parseWazeAlerts(await get(liveMapUri(here)));
    } catch (_) {
      try {
        return parseWazeAlerts(await get(rtserverUri(here)));
      } catch (httpError) {
        throw sabreError ?? httpError;
      }
    }
  }
}

Future<String> wazeHttpGet(Uri uri) async {
  final client = HttpClient();
  try {
    final request = await client.getUrl(uri).timeout(const Duration(seconds: 8));
    request.headers.set(HttpHeaders.userAgentHeader,
        'Mozilla/5.0 (Linux; Android 14; Pixel) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/128.0.0.0 Mobile Safari/537.36');
    request.headers.set(HttpHeaders.refererHeader, 'https://www.waze.com/live-map');
    request.headers.set(HttpHeaders.acceptHeader, 'application/json, text/plain, */*');
    final response =
        await request.close().timeout(const Duration(seconds: 8));
    final body = await utf8.decodeStream(response);
    if (response.statusCode < 200 || response.statusCode >= 300) {
      throw HttpException('Waze HTTP ${response.statusCode}', uri: uri);
    }
    return body;
  } finally {
    client.close(force: true);
  }
}
