package com.maevebaksa.flapper

import android.os.SystemClock
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.withContext
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.NetworkInterface
import java.net.SocketTimeoutException

/** Talks to the robot's plain-text UDP protocol (see ../../README.md). */
class RobotClient {

    /** Sends [cmd] every 150 ms until the robot answers or [timeoutMs] passes. Null = no reply.
     *  Repeating matters: a deep-sleeping robot only listens for ~1 s every poll interval. */
    suspend fun send(ip: String, port: Int, cmd: String, timeoutMs: Long): String? =
        withContext(Dispatchers.IO) {
            val addr = try { InetAddress.getByName(ip.trim()) } catch (e: Exception) { return@withContext null }
            DatagramSocket().use { s ->
                s.connect(addr, port) // reject replies from other devices
                s.soTimeout = 150
                val data = cmd.toByteArray()
                val buf = ByteArray(4096)
                val deadline = SystemClock.elapsedRealtime() + timeoutMs
                while (SystemClock.elapsedRealtime() < deadline) {
                    currentCoroutineContext().ensureActive()
                    try {
                        s.send(DatagramPacket(data, data.size, addr, port))
                        val p = DatagramPacket(buf, buf.size)
                        s.receive(p)
                        return@withContext String(p.data, 0, p.length)
                    } catch (_: SocketTimeoutException) {
                    } catch (e: java.io.IOException) {
                        return@withContext null
                    }
                }
                null
            }
        }

    /** Broadcasts "status" and collects (ip, reply) from every robot that answers. */
    suspend fun discover(port: Int, listenMs: Long = 3000): List<Pair<String, String>> =
        withContext(Dispatchers.IO) {
            val found = LinkedHashMap<String, String>()
            val targets = mutableSetOf<InetAddress>(InetAddress.getByName("255.255.255.255"))
            try {
                for (ni in NetworkInterface.getNetworkInterfaces()) {
                    if (!ni.isUp || ni.isLoopback) continue
                    for (ia in ni.interfaceAddresses) ia.broadcast?.let { targets.add(it) }
                }
            } catch (_: Exception) {}

            DatagramSocket().use { s ->
                s.broadcast = true
                s.soTimeout = 150
                val data = "status".toByteArray()
                val buf = ByteArray(4096)
                val deadline = SystemClock.elapsedRealtime() + listenMs
                var lastSend = 0L
                while (SystemClock.elapsedRealtime() < deadline) {
                    currentCoroutineContext().ensureActive()
                    if (SystemClock.elapsedRealtime() - lastSend > 600) {
                        for (t in targets) try { s.send(DatagramPacket(data, data.size, t, port)) } catch (_: Exception) {}
                        lastSend = SystemClock.elapsedRealtime()
                    }
                    try {
                        val p = DatagramPacket(buf, buf.size)
                        s.receive(p)
                        val text = String(p.data, 0, p.length)
                        if (text.startsWith("state=")) found[p.address.hostAddress ?: continue] = text
                    } catch (_: SocketTimeoutException) {}
                }
            }
            found.map { it.key to it.value }
        }

    companion object {
        /** "state=flap strength=45 ..." -> map */
        fun parseStatus(text: String): Map<String, String> =
            text.split(' ').mapNotNull {
                val i = it.indexOf('=')
                if (i > 0) it.substring(0, i) to it.substring(i + 1) else null
            }.toMap()
    }
}
