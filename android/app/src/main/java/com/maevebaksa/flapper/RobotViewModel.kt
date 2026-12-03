package com.maevebaksa.flapper

import android.app.Application
import android.content.Context
import android.os.SystemClock
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt

class RobotViewModel(app: Application) : AndroidViewModel(app) {
    private val prefs = app.getSharedPreferences("flapper", Context.MODE_PRIVATE)
    private val client = RobotClient()

    var ip by mutableStateOf(prefs.getString("ip", "") ?: "")
        private set
    var port by mutableStateOf(prefs.getInt("port", 4210).toString())
        private set
    var flipBias by mutableStateOf(false) // Reversal is applied once, on the fish.
        private set
    var trim by mutableFloatStateOf(0f)
        private set
    private var steeringDirty = false
    var autoRefresh by mutableStateOf(prefs.getBoolean("auto", true))
        private set

    var status by mutableStateOf<Map<String, String>>(emptyMap())
        private set
    var online by mutableStateOf(false)
        private set
    var busy by mutableStateOf(false)          // a state command is being retried
        private set
    var finding by mutableStateOf(false)
        private set
    var pollInput by mutableStateOf("10")
    var beaconId by mutableStateOf(prefs.getString("beaconId", "1") ?: "1")
    var arrivalInput by mutableStateOf(prefs.getString("arrival", "-45") ?: "-45")
    var beaconReadings by mutableStateOf("No BLE measurements yet")
        private set
    var driving by mutableStateOf(false)
        private set
    private var driveJob: Job? = null
    private var driveGeneration = 0
    private fun cancelDrive() { ++driveGeneration; driveJob?.cancel(); driving = false }

    // Tuning, shown on sliders. Synced from the robot unless the user just touched them.
    var strength by mutableFloatStateOf(45f)
    var frequency by mutableFloatStateOf(2.5f)
    var bias by mutableFloatStateOf(0f)        // -100 left .. +100 right, as displayed
    var ampMode by mutableStateOf(false)
    private var holdSyncUntil = 0L

    val log = mutableStateListOf<String>()

    private val portNum get() = port.toIntOrNull()?.takeIf { it in 1..65535 } ?: 4210
    private var stateJob: Job? = null
    private var pollJob: Job? = null
    private var misses = 0

    val robotState: String get() = status["state"] ?: "unknown"

    // ---------------------------------------------------------------- settings

    fun updateIp(v: String) { cancelDrive(); stateJob?.cancel(); steeringDirty = false; ip = v.trim(); prefs.edit().putString("ip", ip).apply() }
    fun updatePort(v: String) {
        cancelDrive(); stateJob?.cancel()
        steeringDirty = false
        port = v.filter { it.isDigit() }.take(5)
        port.toIntOrNull()?.let { prefs.edit().putInt("port", it).apply() }
    }
    fun updateFlip(v: Boolean) { if (busy) return; flipBias = v; steeringDirty = true }
    fun updateTrim(v: Float) { if (busy) return; trim = v.coerceIn(-50f, 50f); steeringDirty = true }
    fun saveSteering() {
        if (ip.isBlank()) return
        val correction = trim.roundToInt(); val reversed = if (flipBias) 1 else 0
        val destination = ip; val destinationPort = portNum
        cancelDrive(); stateJob?.cancel()
        stateJob = viewModelScope.launch {
            busy = true
            try {
                for (cmd in listOf("standby", "steering $correction $reversed", "center", "save")) {
                    val reply = client.send(destination, destinationPort, cmd, 2500)
                    handleReply(reply)
                    if (reply?.startsWith("ok") != true) {
                        addLog("Steering not saved; check connection and update S3 firmware")
                        return@launch
                    }
                }
                bias = 0f; steeringDirty = false; setState("standby")
                addLog("Saved trim $correction and steering reversal $reversed on the fish")
            } finally { busy = false }
        }
    }
    fun updateAuto(v: Boolean) { autoRefresh = v; prefs.edit().putBoolean("auto", v).apply() }

    // ---------------------------------------------------------------- commands

    /** Flap / Standby / Sleep / Wake. Retries for a while so a deep-sleeping robot can be caught. */
    fun sendState(cmd: String) {
        if (ip.isBlank()) { addLog("Enter the robot's IP or tap Find robot"); return }
        cancelDrive(); busy = false
        stateJob?.cancel()
        if (cmd == "flap") { startDriving(); return }
        stateJob = viewModelScope.launch {
            busy = true
            addLog("> $cmd")
            val timeout = if (cmd == "sleep") 5_000L else 30_000L
            val hz = "%.1f".format(Locale.US, frequency)
            val command = if (cmd in listOf("tag", "yellow", "track", "ble")) "$cmd ${strength.roundToInt()} $hz" else cmd
            val r = client.send(ip, portNum, command, timeout)
            busy = false
            handleReply(r)
            when {
                r?.startsWith("ok yellow") == true || r?.startsWith("ok track") == true -> setState("track")
                r?.startsWith("ok tag") == true -> setState("tag")
                r?.startsWith("ok BLE") == true || r?.startsWith("ok beacon") == true -> setState("beacon")
                r?.startsWith("ok UDP") == true -> setState("standby")
                r?.startsWith("ok flap") == true -> setState("flap")
                r?.startsWith("ok standby") == true || r?.startsWith("ok awake") == true -> setState("standby")
                r?.startsWith("ok sleep") == true -> setState("sleep")
            }
            if (r != null && robotState != "sleep") refresh(silent = true)
        }
    }

    private fun startDriving() {
        val destination = ip; val destinationPort = portNum
        val generation = driveGeneration
        driving = true
        driveJob = viewModelScope.launch {
            try {
                while (isActive) {
                    val turn = bias.roundToInt()
                    val hz = "%.1f".format(Locale.US, frequency)
                    val reply = client.send(destination, destinationPort, "drive ${strength.roundToInt()} $hz $turn", 300)
                    if (reply?.startsWith("ok drive") != true) { addLog("Manual drive stopped: no acknowledgement"); break }
                    setState("flap")
                    delay(100)
                }
            } finally { if (generation == driveGeneration) driving = false }
        }
    }

    fun followBeacon() {
        val id = beaconId.toIntOrNull()
        val threshold = arrivalInput.toIntOrNull()
        if (id == null || id !in 1..16 || threshold == null || threshold !in -100..-20) {
            addLog("Use beacon ID 1–16 and arrival RSSI -100 to -20 dBm"); return
        }
        cancelDrive(); stateJob?.cancel()
        prefs.edit().putString("beaconId", beaconId).putString("arrival", arrivalInput).apply()
        stateJob = viewModelScope.launch {
            val reply = client.send(ip, portNum, "arrival $threshold", 1000)
            handleReply(reply)
            if (reply?.startsWith("ok") == true) {
                val follow = client.send(ip, portNum, "beacon $id", 1000)
                handleReply(follow)
                if (follow?.startsWith("ok") == true) setState("beacon")
            }
        }
    }

    fun scanBeacons() {
        viewModelScope.launch {
            if (robotState != "beacon") { addLog("Select BLE mode first"); return@launch }
            val reply = client.send(ip, portNum, "beacons", 1000)
            beaconReadings = reply ?: "No reply"
        }
    }

    fun cancelPending() { stateJob?.cancel(); busy = false; addLog("cancelled") }

    /** Tuning and setup commands: short timeout, no retries beyond a couple of seconds. */
    fun sendQuick(cmd: String, refreshAfter: Boolean = false) {
        if (ip.isBlank()) return
        viewModelScope.launch {
            addLog("> $cmd")
            val r = client.send(ip, portNum, cmd, 2_500)
            handleReply(r)
            if (r != null && refreshAfter) refresh(silent = true)
        }
    }

    fun setCameraOrientation(mirror: Boolean, flip: Boolean) {
        if (busy || ip.isBlank()) return
        val mode = when (robotState) { "tag" -> "tag"; "track" -> "yellow"; else -> return }
        val destination=ip; val destinationPort=portNum
        viewModelScope.launch {
            busy=true
            try {
                for (cmd in listOf("${mode}mirror ${if (mirror) 1 else 0}", "${mode}flip ${if (flip) 1 else 0}", "save")) {
                    val reply=client.send(destination,destinationPort,cmd,2500)
                    handleReply(reply)
                    if (reply?.startsWith("ok")!=true) return@launch
                }
                refresh(silent=true)
            } finally { busy=false }
        }
    }

    fun commitBias() {
        holdSync()
        val v = bias.roundToInt()
        sendQuick("bias $v")
    }
    fun setBiasPreset(v: Int) { bias = v.toFloat(); commitBias() }
    fun commitStrength() { holdSync(); sendQuick("strength ${strength.roundToInt()}") }
    fun commitFreq() { holdSync(); sendQuick("freq ${"%.1f".format(Locale.US, frequency)}") }
    fun setMode(amp: Boolean) { ampMode = amp; holdSync(); sendQuick(if (amp) "mode amp" else "mode time") }
    fun savePoll() { pollInput.toIntOrNull()?.let { sendQuick("poll ${it.coerceIn(1, 3600)}", true) } }
    fun saveToRobot() = sendQuick("save")
    fun openPortal() = sendQuick("portal")

    private fun holdSync() { holdSyncUntil = SystemClock.elapsedRealtime() + 4_000 }

    // ---------------------------------------------------------------- status

    fun refresh(silent: Boolean = false) {
        if (ip.isBlank()) return
        viewModelScope.launch {
            if (!silent) addLog("> status")
            val r = client.send(ip, portNum, "status", if (silent) 1_000 else 2_500)
            if (r == null) {
                misses++
                if (!silent) addLog("  no reply")
                if (misses >= 2 || !silent) online = false
            } else {
                misses = 0
                online = true
                if (!silent) addLog("< $r")
                applyStatus(r)
            }
        }
    }

    private fun applyStatus(text: String) {
        if (!text.startsWith("state=")) return
        val m = RobotClient.parseStatus(text)
        status = m
        if (!steeringDirty) {
            m["trim"]?.toFloatOrNull()?.let { trim = it }
            m["reverse"]?.let { flipBias = it == "1" }
        }
        m["beacons"]?.let { beaconReadings = if (it.isBlank()) "No fresh beacons" else it }
        if (SystemClock.elapsedRealtime() > holdSyncUntil) {
            m["strength"]?.toFloatOrNull()?.let { strength = it }
            m["freq"]?.toFloatOrNull()?.let { frequency = it }
            m["bias"]?.toFloatOrNull()?.let { bias = it }
            m["mode"]?.let { ampMode = it == "amp" }
        }
        m["poll"]?.let { pollInput = it }
    }

    private fun setState(s: String) { status = status + ("state" to s) }

    private fun handleReply(r: String?) {
        if (r == null) {
            online = false
            addLog("  no reply (asleep until its next poll, wrong IP, or different Wi-Fi)")
        } else {
            online = true
            misses = 0
            addLog("< $r")
            applyStatus(r)
        }
    }

    fun findRobot() {
        if (finding) return
        viewModelScope.launch {
            finding = true
            addLog("Searching the network...")
            val found = client.discover(portNum)
            finding = false
            if (found.isEmpty()) {
                addLog("  no robot found. Join the same Wi-Fi/hotspot; a sleeping robot answers only at its next poll")
            } else {
                val (addr, reply) = found.first()
                updateIp(addr)
                online = true
                applyStatus(reply)
                addLog("Found robot at $addr" + if (found.size > 1) " (+${found.size - 1} more)" else "")
            }
        }
    }

    /** Called from the activity's start/stop: poll the robot only while the app is visible. */
    fun onForeground(fg: Boolean) {
        pollJob?.cancel()
        if (!fg) {
            stateJob?.cancel(); busy = false
            if (driving) { cancelDrive(); sendQuick("standby") }
            return
        }
        pollJob = viewModelScope.launch {
            while (isActive) {
                if (autoRefresh && ip.isNotBlank() && !busy && robotState != "sleep") refresh(silent = true)
                delay(4_000)
            }
        }
    }

    private fun addLog(line: String) {
        val t = SimpleDateFormat("HH:mm:ss", Locale.US).format(Date())
        log.add("$t  $line")
        while (log.size > 80) log.removeAt(0)
    }
}
