package org.androidsdr.app

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.IBinder
import android.os.PowerManager
import kotlinx.coroutines.MainScope
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch

/**
 * Keeps the process and the CPU awake while receiving. The receiver itself is in [Radio].
 * It stops itself: Android kills an app that stops a foreground service before `startForeground` was called.
 */
class RadioService : Service() {
    private var lock: PowerManager.WakeLock? = null
    private val scope = MainScope()
    private var lastStart = 0

    override fun onBind(intent: Intent?): IBinder? = null

    override fun attachBaseContext(base: Context) = super.attachBaseContext(Language.wrap(base))

    override fun onCreate() {
        super.onCreate()
        lock = getSystemService(PowerManager::class.java).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "androidsdr:radio").apply { acquire() }
        scope.launch { Radio.state.collect { if (it.phase == Phase.IDLE && lastStart != 0) stopSelfResult(lastStart) } }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        getSystemService(NotificationManager::class.java)
            .createNotificationChannel(NotificationChannel("radio", getString(R.string.channel), NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE)
        val stop = PendingIntent.getService(this, 1, Intent(this, RadioService::class.java).setAction(STOP), PendingIntent.FLAG_IMMUTABLE)
        val n = Notification.Builder(this, "radio").setSmallIcon(android.R.drawable.stat_sys_headset).setContentTitle(getString(R.string.app_name))
            .setContentText(getString(R.string.channel)).setContentIntent(open).setOngoing(true)
            .addAction(Notification.Action.Builder(null, getString(R.string.stop), stop).build()).build()
        startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
        if (intent?.action == STOP) Radio.stop()
        lastStart = startId
        if (Radio.state.value.phase == Phase.IDLE) stopSelfResult(startId)      // it failed before the service was up
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        scope.cancel()
        lock?.release()
        super.onDestroy()
    }

    private companion object { const val STOP = "stop" }
}
