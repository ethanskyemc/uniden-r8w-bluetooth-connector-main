/// Download / clear controls for the phone-side OSM cache.
library;

import 'package:flutter/material.dart';

import '../road/road_controller.dart';
import '../theme.dart';

class RoadOfflineActions extends StatelessWidget {
  const RoadOfflineActions({super.key, required this.road});

  final RoadController road;

  @override
  Widget build(BuildContext context) {
    final cache = road.store;
    final hasMap = cache?.hasMap == true;
    return Padding(
      padding: const EdgeInsets.fromLTRB(16, 0, 16, 12),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(
            cache?.statusLine ??
                'Download Los Angeles (or the area around you) so the '
                    'speed-limit plate keeps working without cell data. '
                    'GPS still comes from this phone. If Overpass stops, tap '
                    'again — finished tiles are kept.',
            style: const TextStyle(color: R8wColors.faint, fontSize: 12),
          ),
          if (road.downloading) ...[
            const SizedBox(height: 10),
            LinearProgressIndicator(
              value: road.downloadFraction == 0 ? null : road.downloadFraction,
              color: R8wColors.accent,
              backgroundColor: R8wColors.line,
            ),
            const SizedBox(height: 6),
            Text(road.downloadLabel,
                style: const TextStyle(color: R8wColors.muted, fontSize: 12)),
          ] else ...[
            const SizedBox(height: 8),
            Wrap(
              spacing: 8,
              runSpacing: 8,
              children: [
                FilledButton(
                  onPressed: road.downloadLosAngeles,
                  child: const Text('Download Los Angeles'),
                ),
                OutlinedButton(
                  onPressed: road.downloadAroundMe,
                  child: const Text('This area'),
                ),
                if (hasMap)
                  TextButton(
                    onPressed: road.clearOfflineMap,
                    child: const Text('Clear map'),
                  ),
              ],
            ),
            if (road.downloadLabel.isNotEmpty)
              Padding(
                padding: const EdgeInsets.only(top: 6),
                child: Text(road.downloadLabel,
                    style: const TextStyle(
                        color: R8wColors.muted, fontSize: 12)),
              ),
          ],
        ],
      ),
    );
  }
}
