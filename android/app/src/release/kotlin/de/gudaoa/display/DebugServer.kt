// SPDX-License-Identifier: MIT
package de.gudaoa.display

/** Release builds have no TCP access. */
object DebugServer {
    fun start(): AutoCloseable? = null
}
