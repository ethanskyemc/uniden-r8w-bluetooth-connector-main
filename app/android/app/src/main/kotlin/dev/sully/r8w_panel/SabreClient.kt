package dev.sully.r8w_panel

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.util.Log
import org.json.JSONArray
import org.json.JSONObject
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

/**
 * SABRE host for official WzSabre (`app.sabre.wzsabre`).
 *
 * Official WzSabre replies with an implicit broadcast (no target class).
 * Manifest-registered receivers do not get those on Android 8+, so we
 * register a dynamic exported receiver. We also start WorkerService the
 * same way Highway Radar does, because Pixel / Android 16 BFSL can drop
 * a broadcast-only wakeup.
 */
object SabreClient {
    private const val TAG = "R8wSabre"
    private const val PLUGIN = "app.sabre.wzsabre"
    private const val RECEIVER = "app.sabre.wzsabre.MainBroadcastReceiver"
    private const val SERVICE = "app.sabre.wzsabre.WorkerService"
    private const val ALT_ACTIVITY = "app.sabre.wzsabre.AltStartupActivity"
    private const val ALT_ACTION = "com.app.wzsabre.AltStartupActivity"
    private const val HANDSHAKE = "app.sabre.wzsabre.HANDSHAKE"
    private const val DEFAULT_REQUEST = "app.sabre.wzsabre.REQUEST"
    const val HELLO_ACTION = "dev.sully.r8w_panel.SABRE_HELLO"
    const val FETCH_ACTION = "dev.sully.r8w_panel.SABRE_FETCH"

    @Volatile private var requestAction: String = DEFAULT_REQUEST
    @Volatile private var handshakeAttempted = false
    @Volatile private var registered = false
    @Volatile private var altStartupAttempted = false

    private val helloLatch = AtomicReference<CountDownLatch?>(null)
    private val fetchWaiter = AtomicReference<FetchWaiter?>(null)
    private val mainHandler = Handler(Looper.getMainLooper())

    private data class FetchWaiter(
        val requestId: String,
        val latch: CountDownLatch,
        val alerts: JSONArray = JSONArray(),
        @Volatile var nBatches: Int = 1,
        @Volatile var seen: Int = 0,
        @Volatile var error: String? = null,
    )

    fun fetch(context: Context, lat: Double, lon: Double, radiusM: Double): String {
        val app = context.applicationContext
        ensureInstalled(app)
        ensureReceiver(app)
        handshake(app)
        return try {
            requestAlerts(app, lat, lon, radiusM)
        } catch (first: Exception) {
            if (altStartupAttempted) throw first
            Log.w(TAG, "first fetch failed (${first.message}); trying AltStartup")
            altStartup(app)
            Thread.sleep(1500)
            handshakeAttempted = false
            handshake(app)
            requestAlerts(app, lat, lon, radiusM)
        }
    }

    private fun ensureInstalled(context: Context) {
        try {
            if (Build.VERSION.SDK_INT >= 33) {
                context.packageManager.getPackageInfo(
                    PLUGIN,
                    PackageManager.PackageInfoFlags.of(0),
                )
            } else {
                @Suppress("DEPRECATION")
                context.packageManager.getPackageInfo(PLUGIN, 0)
            }
        } catch (_: PackageManager.NameNotFoundException) {
            throw IllegalStateException(
                "WzSabre is not installed. Sideload WzSabre and open it once.",
            )
        }
    }

    fun ensureReceiver(context: Context) {
        if (registered) return
        synchronized(this) {
            if (registered) return
            val app = context.applicationContext
            val filter = IntentFilter().apply {
                addAction(HELLO_ACTION)
                addAction(FETCH_ACTION)
            }
            val receiver = ReplyReceiver
            if (Build.VERSION.SDK_INT >= 33) {
                app.registerReceiver(receiver, filter, Context.RECEIVER_EXPORTED)
            } else {
                @Suppress("DEPRECATION")
                app.registerReceiver(receiver, filter)
            }
            registered = true
            Log.i(TAG, "dynamic SABRE receiver registered")
        }
    }

    private fun handshake(context: Context) {
        if (handshakeAttempted) return
        handshakeAttempted = true
        val latch = CountDownLatch(1)
        helloLatch.set(latch)
        val payload = JSONObject()
            .put("protocol_version", 1)
            .put("response_action", HELLO_ACTION)
            .toString()
        sendToPlugin(context, HANDSHAKE, payload, hello = true)
        val ok = latch.await(8, TimeUnit.SECONDS)
        helloLatch.set(null)
        Log.i(TAG, "handshake " + if (ok) "ok action=$requestAction" else "timeout (continuing)")
    }

    private fun requestAlerts(
        context: Context,
        lat: Double,
        lon: Double,
        radiusM: Double,
    ): String {
        val requestId = UUID.randomUUID().toString()
        val waiter = FetchWaiter(requestId, CountDownLatch(1))
        fetchWaiter.set(waiter)
        val payload = JSONObject()
            .put("request_id", requestId)
            .put("lat", lat)
            .put("lon", lon)
            .put("radius_m", radiusM)
            .put("response_action", FETCH_ACTION)
            .toString()
        sendToPlugin(context, requestAction, payload, hello = false)
        val ok = waiter.latch.await(25, TimeUnit.SECONDS)
        fetchWaiter.set(null)
        if (!ok) {
            throw IllegalStateException(
                "WzSabre didn't answer. Leave WzSabre open, then try Waze alerts again.",
            )
        }
        waiter.error?.let { throw IllegalStateException(it) }
        val root = JSONObject()
        root.put("request_id", requestId)
        root.put("error_message", JSONObject.NULL)
        val response = JSONObject()
        response.put("n_batches", 1)
        response.put("batch_id", 0)
        response.put("alerts", waiter.alerts)
        root.put("response", response)
        Log.i(TAG, "fetch ok alerts=${waiter.alerts.length()}")
        return root.toString()
    }

    private fun sendToPlugin(context: Context, action: String, data: String, hello: Boolean) {
        val reply = if (hello) HELLO_ACTION else FETCH_ACTION
        fun fill(intent: Intent) {
            intent.putExtra("data", data)
            intent.putExtra("response_action", reply)
            intent.addFlags(Intent.FLAG_INCLUDE_STOPPED_PACKAGES)
        }

        val explicit = Intent(action)
        explicit.setClassName(PLUGIN, RECEIVER)
        fill(explicit)
        context.sendBroadcast(explicit)

        val pkgOnly = Intent(action)
        pkgOnly.setPackage(PLUGIN)
        fill(pkgOnly)
        context.sendBroadcast(pkgOnly)

        val service = Intent(action)
        service.setClassName(PLUGIN, SERVICE)
        fill(service)
        try {
            if (Build.VERSION.SDK_INT >= 26) {
                context.startForegroundService(service)
            } else {
                context.startService(service)
            }
        } catch (e: Exception) {
            Log.w(TAG, "startForegroundService failed: ${e.message}")
            try {
                context.startService(service)
            } catch (e2: Exception) {
                Log.w(TAG, "startService failed: ${e2.message}")
            }
        }
    }

    private fun altStartup(context: Context) {
        altStartupAttempted = true
        val launched = CountDownLatch(1)
        mainHandler.post {
            try {
                val intent = Intent(ALT_ACTION)
                intent.setClassName(PLUGIN, ALT_ACTIVITY)
                intent.putExtra("callback_app", context.packageName)
                intent.putExtra("callback_component", "dev.sully.r8w_panel.MainActivity")
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                context.startActivity(intent)
                Log.i(TAG, "AltStartup launched")
            } catch (e: Exception) {
                Log.w(TAG, "AltStartup failed: ${e.message}")
            } finally {
                launched.countDown()
            }
        }
        launched.await(3, TimeUnit.SECONDS)
    }

    fun onHello(data: String?) {
        Log.i(TAG, "hello reply ${data?.take(160)}")
        if (!data.isNullOrEmpty()) {
            try {
                val json = JSONObject(data)
                val action = json.optString("request_action", "")
                if (action.isNotEmpty()) requestAction = action
            } catch (_: Exception) {
            }
        }
        helloLatch.get()?.countDown()
    }

    fun onFetch(data: String?) {
        val waiter = fetchWaiter.get() ?: return
        if (data.isNullOrEmpty()) return
        Log.i(TAG, "fetch reply ${data.take(160)}")
        try {
            val json = JSONObject(data)
            if (json.optString("request_id") != waiter.requestId) return
            val err = json.optString("error_message", "")
            if (err.isNotEmpty() && err != "null") {
                waiter.error = err
                waiter.latch.countDown()
                return
            }
            val response = json.optJSONObject("response") ?: return
            waiter.nBatches = response.optInt("n_batches", 1).coerceAtLeast(1)
            val batch = response.optJSONArray("alerts")
            if (batch != null) {
                for (i in 0 until batch.length()) {
                    waiter.alerts.put(batch.get(i))
                }
            }
            waiter.seen += 1
            if (waiter.seen >= waiter.nBatches) waiter.latch.countDown()
        } catch (e: Exception) {
            waiter.error = e.message
            waiter.latch.countDown()
        }
    }

    private object ReplyReceiver : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            val data = intent.getStringExtra("data")
            when (intent.action) {
                HELLO_ACTION -> onHello(data)
                FETCH_ACTION -> onFetch(data)
            }
        }
    }
}
