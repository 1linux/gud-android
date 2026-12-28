// SPDX-License-Identifier: MIT
package de.gudaoa.display

import android.os.ParcelFileDescriptor
import android.util.Log
import java.io.IOException
import java.net.InetAddress
import java.net.ServerSocket
import kotlin.concurrent.thread

/** Debug builds only: the tunnel over TCP on loopback, for `adb forward tcp:27750 tcp:27750`. */
object DebugServer {
    private const val PORT = 27750

    fun start(): AutoCloseable? {
        val server = try {
            ServerSocket(PORT, 1, InetAddress.getByName("127.0.0.1"))
        } catch (e: IOException) {
            Log.w("gud-aoa", "debug server", e)
            return null
        }
        thread(name = "tcp-reader") {
            try {
                while (true) {
                    server.accept().use {
                        it.tcpNoDelay = true
                        Native.run(ParcelFileDescriptor.fromSocket(it).detachFd(), false, true)
                    }
                }
            } catch (e: IOException) {
                Log.i("gud-aoa", "debug server stopped")
            }
        }
        return server
    }
}
