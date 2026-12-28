// SPDX-License-Identifier: MIT
package de.gudaoa.display

import android.app.Activity
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.PixelFormat
import android.hardware.display.DisplayManager
import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbManager
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.view.Gravity
import android.view.OrientationEventListener
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowManager
import android.widget.CheckBox
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView

class MainActivity : Activity(), SurfaceHolder.Callback {
    /** The fixed settings still turn by 180 degrees, portrait with [settled]; the PC does not notice. */
    private enum class Orientation(val label: Int, val request: Int) {
        LANDSCAPE(R.string.landscape, ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE),
        PORTRAIT(R.string.portrait, ActivityInfo.SCREEN_ORIENTATION_PORTRAIT),
        AUTO(R.string.automatic, ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR),
    }

    private lateinit var usb: UsbManager
    private lateinit var panel: LinearLayout
    private lateinit var statusText: TextView
    private lateinit var closeButton: View
    private val ui = Handler(Looper.getMainLooper())
    private val worker = HandlerThread("orientation").apply { start() }
    private val workerHandler = Handler(worker.looper)
    private var orientation = Orientation.LANDSCAPE
    private var upsideDown = false
    private var minimizeOnTurn = false
    private var position = -1  // quarter turns, as last measured
    private var home = -1  // position in which the display is used
    private var askedPermission = false  // for the accessory that is attached now
    private var unpermittedTicks = 0
    private var panelPinned = false
    private var wasShowing = false
    private var lastFrames = 0L

    private val permissionReceiver = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) = startDisplayService()
    }

    private val tilt by lazy {
        object : OrientationEventListener(this) {
            override fun onOrientationChanged(degrees: Int) {
                if (degrees == ORIENTATION_UNKNOWN) return  // lying flat keeps the last position
                if ((degrees + 30) % 90 > 60) return  // between two positions
                val now = (degrees + 30) / 90 % 4
                if (now == position) return
                position = now
                ui.removeCallbacks(settled)
                ui.postDelayed(settled, SETTLE_MS)
            }
        }
    }

    /**
     * The device rests in a new position. Turns the portrait setting by 180 degrees: Android itself
     * does not do this if the vendor has not allowed all rotations or the user has locked rotation,
     * so the app draws upside down.
     */
    private val settled = Runnable {
        if (minimizeOnTurn && wasShowing && home >= 0 && position != home) {
            minimize()
            return@Runnable
        }
        home = position
        if (position % 2 != 0 || upsideDown == (position == 2)) return@Runnable
        upsideDown = position == 2
        getPreferences(MODE_PRIVATE).edit().putBoolean(KEY_UPSIDE_DOWN, upsideDown).apply()
        applyFlip()
    }

    /** A turn by 180 degrees is no configuration change. */
    private val displayListener = object : DisplayManager.DisplayListener {
        override fun onDisplayAdded(id: Int) {}
        override fun onDisplayRemoved(id: Int) {}
        override fun onDisplayChanged(id: Int) = applyFlip()
    }

    private val reportOrientation = Runnable {
        val landscape = when (orientation) {
            Orientation.LANDSCAPE -> true
            Orientation.PORTRAIT -> false
            Orientation.AUTO -> resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
        }
        workerHandler.post { Native.setLandscape(landscape) }
    }

    private val tick = object : Runnable {
        override fun run() {
            updateStatus()
            ui.postDelayed(this, 1000)
        }
    }

    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        usb = getSystemService(Context.USB_SERVICE) as UsbManager
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        val saved = getPreferences(MODE_PRIVATE).getString(KEY_ORIENTATION, null)
        orientation = Orientation.values().firstOrNull { it.name == saved } ?: Orientation.LANDSCAPE
        upsideDown = getPreferences(MODE_PRIVATE).getBoolean(KEY_UPSIDE_DOWN, false)
        minimizeOnTurn = getPreferences(MODE_PRIVATE).getBoolean(KEY_MINIMIZE, false)

        val picture = SurfaceView(this)
        picture.holder.addCallback(this)
        picture.setOnClickListener {
            panelPinned = panel.visibility != View.VISIBLE
            updateStatus()
        }
        panel = buildPanel()
        // Android cuts the panel along its position before the rotation, unless this is off. The
        // picture lies behind the window and then needs an alpha channel to show through.
        window.setFormat(PixelFormat.TRANSLUCENT)
        val root = object : FrameLayout(this) {
            override fun requestTransparentRegion(child: View?) {}
        }
        setContentView(root.apply {
            setBackgroundColor(Color.BLACK)
            addView(picture)
            addView(panel, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.CENTER))
        })
        registerReceiver(permissionReceiver, IntentFilter(ACTION_PERMISSION))
        getSystemService(DisplayManager::class.java).registerDisplayListener(displayListener, ui)
        applyOrientation()
    }

    private fun buildPanel() = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setBackgroundColor(Color.argb(210, 20, 20, 20))
        setPadding(48, 32, 48, 32)
        statusText = TextView(context).apply { textSize = 20f; setTextColor(Color.WHITE) }
        val minimizeButton = symbol("–", R.string.minimize) { minimize() }
        closeButton = symbol("✕", R.string.close) { closeApp() }
        addView(LinearLayout(context).apply {
            addView(statusText, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, 1f).apply { gravity = Gravity.CENTER_VERTICAL })
            val size = (48 * resources.displayMetrics.density).toInt()  // recommended touch target
            addView(minimizeButton, LinearLayout.LayoutParams(size, size))
            addView(closeButton, LinearLayout.LayoutParams(size, size))
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        addView(RadioGroup(context).apply {
            setPadding(0, 24, 0, 0)
            for (o in Orientation.values()) {
                addView(RadioButton(context).apply { id = o.ordinal + 1; setText(o.label); textSize = 18f })
            }
            check(this@MainActivity.orientation.ordinal + 1)
            setOnCheckedChangeListener { _, id ->
                this@MainActivity.orientation = Orientation.values()[id - 1]
                getPreferences(MODE_PRIVATE).edit()
                    .putString(KEY_ORIENTATION, this@MainActivity.orientation.name).apply()
                applyOrientation()
            }
        })
        addView(CheckBox(context).apply {
            setText(R.string.minimize_on_turn)
            textSize = 18f
            isChecked = minimizeOnTurn
            setOnCheckedChangeListener { _, on ->
                minimizeOnTurn = on
                getPreferences(MODE_PRIVATE).edit().putBoolean(KEY_MINIMIZE, on).apply()
            }
        }, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { topMargin = 24 })
    }

    private fun symbol(sign: String, description: Int, action: () -> Unit) = TextView(this).apply {
        text = sign
        contentDescription = getString(description)
        textSize = 24f
        gravity = Gravity.CENTER
        setTextColor(Color.WHITE)
        setOnClickListener { action() }
    }

    /** The connection stays, the PC keeps its display. Back through the notification or the app icon. */
    private fun minimize() {
        panelPinned = false
        moveTaskToBack(true)
    }

    private fun closeApp() {
        stopService(Intent(this, DisplayService::class.java))
        finishAndRemoveTask()
    }

    private fun applyFlip() {
        val flip = orientation == Orientation.PORTRAIT &&
            upsideDown != (windowManager.defaultDisplay.rotation == Surface.ROTATION_180)
        Native.setFlipped(flip)
        panel.rotation = if (flip) 180f else 0f
    }

    private fun applyOrientation() {
        requestedOrientation = orientation.request
        applyFlip()
        scheduleOrientationReport(if (Native.readStatus().connected) SETTLE_MS else 0)
    }

    /** The desktop only follows once the new orientation has been stable for a while. */
    private fun scheduleOrientationReport(delay: Long) {
        ui.removeCallbacks(reportOrientation)
        // A turn that minimizes the app must not reach the PC first.
        ui.postDelayed(reportOrientation, if (minimizeOnTurn) 2 * delay else delay)
    }

    override fun onConfigurationChanged(config: Configuration) {
        super.onConfigurationChanged(config)
        scheduleOrientationReport(SETTLE_MS)
    }

    override fun onStart() {
        super.onStart()
        DisplayService.activityVisible = true
        position = -1
        home = -1
        tilt.enable()
        scheduleOrientationReport(SETTLE_MS)
        ui.post(tick)
    }

    override fun onResume() {
        super.onResume()
        startDisplayService()
    }

    override fun onStop() {
        super.onStop()
        DisplayService.activityVisible = false
        tilt.disable()
        ui.removeCallbacks(settled)
        ui.removeCallbacks(reportOrientation)
        ui.removeCallbacks(tick)
        if (!Native.readStatus().connected && !DisplayService.busy) stopService(Intent(this, DisplayService::class.java))
    }

    override fun onDestroy() {
        unregisterReceiver(permissionReceiver)
        getSystemService(DisplayManager::class.java).unregisterDisplayListener(displayListener)
        ui.removeCallbacks(reportOrientation)
        worker.quitSafely()
        super.onDestroy()
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        if (intent.action == UsbManager.ACTION_USB_ACCESSORY_ATTACHED) DisplayService.ended = false
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
            View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
            View.SYSTEM_UI_FLAG_LAYOUT_STABLE or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
            View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
    }

    private fun startDisplayService() {
        startForegroundService(Intent(this, DisplayService::class.java))
    }

    /**
     * Normally Android asks when the accessory is attached and starts the app. Asks here if that did
     * not happen, but not while a dialog of Android is open, and once per accessory.
     */
    private fun askPermission(accessory: UsbAccessory) {
        unpermittedTicks++
        if (askedPermission || unpermittedTicks < 2 || !hasWindowFocus()) return
        askedPermission = true
        usb.requestPermission(accessory, PendingIntent.getBroadcast(this, 0,
            Intent(ACTION_PERMISSION).setPackage(packageName), 0))
    }

    private fun updateStatus() {
        val s = Native.readStatus()
        val fps = maxOf(0, s.frames - lastFrames)
        lastFrames = s.frames
        if (s.showing && !wasShowing) panelPinned = false
        wasShowing = s.showing
        // A finished connection may have been replaced by a new accessory.
        val accessory = DisplayService.findAccessory(usb)
        val permitted = accessory != null && usb.hasPermission(accessory)
        if (accessory == null) DisplayService.ended = false
        if (accessory == null || permitted) {
            askedPermission = false
            unpermittedTicks = 0
        } else askPermission(accessory)
        if (permitted && !DisplayService.busy && !DisplayService.ended) startDisplayService()
        val error = Native.lastError()
        statusText.text = buildString {
            append(getString(if (s.connected) R.string.connected else R.string.waiting))
            if (s.connected && s.width > 0) append("\n" + getString(R.string.picture, s.width, s.height, fps))
            if (!s.connected && accessory != null) append("\n" + getString(when {
                !permitted -> R.string.not_permitted
                DisplayService.busy -> R.string.pc_silent
                DisplayService.ended -> R.string.replug
                else -> R.string.cannot_open
            }))
            if (error.isNotEmpty()) append("\n" + getString(R.string.last_error,
                if (error == Native.USB_DISCONNECTED) getString(R.string.usb_disconnected) else error))
        }
        closeButton.visibility = if (s.connected) View.GONE else View.VISIBLE
        panel.visibility = if (!s.showing || panelPinned) View.VISIBLE else View.GONE
    }

    override fun surfaceCreated(holder: SurfaceHolder) {}
    override fun surfaceChanged(holder: SurfaceHolder, format: Int, w: Int, h: Int) = Native.setSurface(holder.surface)
    override fun surfaceDestroyed(holder: SurfaceHolder) = Native.setSurface(null)

    private companion object {
        const val ACTION_PERMISSION = "de.gudaoa.display.PERMISSION"
        const val KEY_ORIENTATION = "orientation"
        const val KEY_UPSIDE_DOWN = "upsideDown"
        const val KEY_MINIMIZE = "minimizeOnTurn"
        const val SETTLE_MS = 500L
    }
}
