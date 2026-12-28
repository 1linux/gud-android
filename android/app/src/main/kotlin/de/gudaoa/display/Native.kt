// SPDX-License-Identifier: MIT
package de.gudaoa.display

import android.view.Surface

/** See src/main/cpp/jni.cpp. */
object Native {
    init {
        System.loadLibrary("gud_display")
    }

    /** Serves one connection until it ends. Takes ownership of [fd]. */
    external fun run(fd: Int, accessory: Boolean, debug: Boolean)
    /** Size and identity for the EDID, takes effect with the next connection. */
    external fun setPanel(shortMm: Int, longMm: Int, shortPx: Int, longPx: Int, serial: Int, name: String)
    external fun setSurface(surface: Surface?)
    /** May block, not for the UI thread. */
    external fun setLandscape(landscape: Boolean)
    /** Draws the picture turned by 180 degrees. */
    external fun setFlipped(flipped: Boolean)
    /** [USB_DISCONNECTED] or a technical description in English. */
    external fun lastError(): String
    const val USB_DISCONNECTED = "usb-disconnected"  // as in jni.cpp
    private external fun status(): LongArray

    class Status(v: LongArray) {
        val connected = v[0] != 0L
        val showing = v[1] != 0L
        val width = v[2]
        val height = v[3]
        val frames = v[4]
        val updates = v[5]
    }

    fun readStatus() = Status(status())
}
