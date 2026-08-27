package dev.sully.r8w_panel

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent

class SabreReplyReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val data = intent.getStringExtra("data")
        when (intent.action) {
            SabreClient.HELLO_ACTION -> SabreClient.onHello(data)
            SabreClient.FETCH_ACTION -> SabreClient.onFetch(data)
        }
    }
}
