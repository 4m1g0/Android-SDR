package org.lizardapps.sdr

import android.Manifest
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.core.content.ContextCompat
import org.lizardapps.sdr.ui.LegalNotice
import org.lizardapps.sdr.ui.ReceiverScreen

private const val ACTION_PERMISSION = "org.lizardapps.sdr.USB_PERMISSION"

class MainActivity : ComponentActivity() {
    private val usb by lazy { getSystemService(UsbManager::class.java) }
    private var waiting = false
    private val notifications = registerForActivityResult(ActivityResultContracts.RequestPermission()) {}

    private val permission = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            val device = dongle()
            if (device != null && usb.hasPermission(device)) Radio.start(device) else Radio.fail(R.string.no_permission)
        }
    }

    override fun attachBaseContext(base: Context) = super.attachBaseContext(Language.wrap(base))

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        window.attributes = window.attributes.apply { preferredRefreshRate = 60f }      // the spectrum has 37 lines a second
        ContextCompat.registerReceiver(this, permission, IntentFilter(ACTION_PERMISSION), ContextCompat.RECEIVER_NOT_EXPORTED)
        if (Build.VERSION.SDK_INT >= 33) notifications.launch(Manifest.permission.POST_NOTIFICATIONS)
        setContent {
            ReceiverScreen(onUsb = ::connect)
            LegalNotice({ if (waiting) connect() }, ::finish)
        }
        if (savedInstanceState == null) attached(intent)
    }

    override fun onStart() {
        super.onStart()
        Radio.takeAudio()
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        attached(intent)
    }

    override fun onDestroy() {
        unregisterReceiver(permission)
        super.onDestroy()
    }

    /** Opened by Android because a dongle was plugged in: the permission comes with it. */
    private fun attached(intent: Intent) {
        if (intent.action == UsbManager.ACTION_USB_DEVICE_ATTACHED) connect()
    }

    private fun dongle(): UsbDevice? = usb.deviceList.values.firstOrNull { isRtl(it) || isHackrf(it) }

    private fun connect() {
        waiting = !Legal.accepted.value                 // plugged in before the notice was accepted: it goes on after
        if (waiting) return
        val device = dongle() ?: return Radio.fail(R.string.no_dongle)
        if (usb.hasPermission(device)) return Radio.start(device)
        // Mutable: Android adds the answer to it.
        usb.requestPermission(device, PendingIntent.getBroadcast(this, 0, Intent(ACTION_PERMISSION).setPackage(packageName), PendingIntent.FLAG_MUTABLE))
    }
}
