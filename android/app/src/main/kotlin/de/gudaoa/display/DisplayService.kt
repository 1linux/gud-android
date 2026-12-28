// SPDX-License-Identifier: MIT
package de.gudaoa.display

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.display.DisplayManager
import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.IBinder
import android.util.DisplayMetrics
import android.util.Log
import android.view.Display
import java.security.SecureRandom
import kotlin.concurrent.thread
import kotlin.math.roundToInt

/** Keeps the connection alive while the activity is in the background. */
class DisplayService : Service() {
    private var debugServer: AutoCloseable? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        val manager = getSystemService(NotificationManager::class.java)
        manager.createNotificationChannel(
            NotificationChannel(CHANNEL, getString(R.string.channel), NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE)
        startForeground(1, Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_display)
            .setContentTitle(getString(R.string.app_name))
            .setContentText(getString(R.string.ready))
            .setContentIntent(open)
            .build())
        describePanel()
        debugServer = DebugServer.start()
    }

    /** The desktop picks its scale from the real size, see edid.hpp. */
    private fun describePanel() {
        val display = getSystemService(DisplayManager::class.java).getDisplay(Display.DEFAULT_DISPLAY)
        val metrics = DisplayMetrics().also { display.getRealMetrics(it) }
        // Mode and dpi both belong to the natural orientation, whatever the rotation is.
        val width = (display.mode.physicalWidth / metrics.xdpi * MM_PER_INCH).roundToInt()
        val height = (display.mode.physicalHeight / metrics.ydpi * MM_PER_INCH).roundToInt()
        val settings = getSharedPreferences("panel", Context.MODE_PRIVATE)
        // Random, so that no real serial number leaves the device.
        val serial = settings.getInt(KEY_SERIAL, 0).takeIf { it != 0 }
            ?: SecureRandom().nextInt(Int.MAX_VALUE).plus(1).also { settings.edit().putInt(KEY_SERIAL, it).apply() }
        // Whole pairs of pixels, and an EDID holds at most 4095.
        val pixels = listOf(display.mode.physicalWidth, display.mode.physicalHeight).map { minOf(it, 4094) and 1.inv() }
        Native.setPanel(minOf(width, height), maxOf(width, height), pixels.min()!!, pixels.max()!!, serial, Build.MODEL)
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        openAccessory()
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        debugServer?.close()
        super.onDestroy()
    }

    /**
     * Ends [ended] when the cable is pulled, also while nothing of the app is visible. Stays
     * registered as long as the process and with it [ended] exist.
     */
    private fun watchDetach() {
        if (watching) return
        watching = true
        applicationContext.registerReceiver(object : BroadcastReceiver() {
            override fun onReceive(c: Context, i: Intent) { ended = false }
        }, IntentFilter(UsbManager.ACTION_USB_ACCESSORY_DETACHED))
    }

    private fun openAccessory() {
        watchDetach()
        val usb = getSystemService(Context.USB_SERVICE) as UsbManager
        val accessory = findAccessory(usb)
        if (accessory == null) ended = false
        if (accessory == null || ended) return
        if (busy || !usb.hasPermission(accessory)) return
        val fd = usb.openAccessory(accessory)
        if (fd == null) {
            Log.w(TAG, "accessory could not be opened")
            return
        }
        busy = true
        Log.i(TAG, "accessory opened")
        thread(name = "accessory-reader") {
            Native.run(fd.detachFd(), true, BuildConfig.DEBUG)
            ended = true
            busy = false
            if (!activityVisible) stopSelf()
        }
    }

    companion object {
        const val TAG = "gud-aoa"
        private const val CHANNEL = "connection"
        private const val KEY_SERIAL = "serial"
        private const val MM_PER_INCH = 25.4f

        /** An accessory connection is open. */
        @Volatile var busy = false
            private set
        @Volatile var activityVisible = false

        /**
         * The last connection broke off. Android lists its accessory for another moment; opening it
         * again would block /dev/usb_accessory and with it the next switch to accessory mode.
         */
        @Volatile var ended = false
        private var watching = false

        fun findAccessory(usb: UsbManager): UsbAccessory? = usb.accessoryList?.firstOrNull {
            it.manufacturer == "gud-aoa" && it.model == "GUD Display" && it.version == "1"
        }
    }
}
