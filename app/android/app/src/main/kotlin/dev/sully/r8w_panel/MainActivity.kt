package dev.sully.r8w_panel

import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodChannel

class MainActivity : FlutterActivity() {
    override fun configureFlutterEngine(flutterEngine: FlutterEngine) {
        super.configureFlutterEngine(flutterEngine)
        SabreClient.ensureReceiver(applicationContext)
        MethodChannel(
            flutterEngine.dartExecutor.binaryMessenger,
            "dev.sully.r8w_panel/sabre",
        ).setMethodCallHandler { call, result ->
            if (call.method != "fetch") {
                result.notImplemented()
                return@setMethodCallHandler
            }
            val lat = call.argument<Double>("lat")
            val lon = call.argument<Double>("lon")
            val radius = call.argument<Double>("radius_m") ?: 3200.0
            if (lat == null || lon == null) {
                result.error("SABRE", "lat/lon missing", null)
                return@setMethodCallHandler
            }
            Thread {
                try {
                    val body = SabreClient.fetch(applicationContext, lat, lon, radius)
                    result.success(body)
                } catch (error: Exception) {
                    result.error("SABRE", error.message ?: "WzSabre failed", null)
                }
            }.start()
        }
    }
}
