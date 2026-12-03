package com.maevebaksa.flapper

import android.content.Intent
import android.net.Uri
import androidx.compose.ui.platform.LocalContext
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.background
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Bedtime
import androidx.compose.material.icons.filled.Pause
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.WbSunny
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.KeyboardArrowUp
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.abs
import kotlin.math.roundToInt

@Composable
fun FlapperScreen(vm: RobotViewModel) {
    Surface(modifier = Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.background) {
        Column(
            modifier = Modifier
                .statusBarsPadding()
                .navigationBarsPadding()
                .verticalScroll(rememberScrollState())
                .padding(horizontal = 16.dp, vertical = 12.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp)
        ) {
            Header(vm)
            ConnectionCard(vm)
            ModeCard(vm)
            if (vm.robotState == "beacon") BeaconCard(vm)
            StateCard(vm)
            SteeringCard(vm)
            TuningCard(vm)
            SteeringSetupCard(vm)
            SetupCard(vm)
            LogCard(vm)
            Spacer(Modifier.height(16.dp))
        }
    }
}

// ------------------------------------------------------------------ header

@Composable
private fun Header(vm: RobotViewModel) {
    val sleeping = vm.robotState == "sleep"
    val (label, color) = when {
        vm.online && sleeping -> "Sleeping" to Color(0xFF7E57C2)
        vm.online -> "Online" to Color(0xFF2E9E5B)
        sleeping -> "Sleeping" to Color(0xFF7E57C2)
        else -> "Offline" to Color(0xFF8A8F98)
    }
    Row(verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text("Flapper", fontSize = 32.sp, fontWeight = FontWeight.Bold)
            Text(
                "Wi-Fi robot controller",
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
        }
        Surface(shape = RoundedCornerShape(50), color = color.copy(alpha = 0.16f)) {
            Row(Modifier.padding(horizontal = 12.dp, vertical = 7.dp), verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.size(9.dp).background(color, CircleShape))
                Spacer(Modifier.width(8.dp))
                Text(label, color = color, fontWeight = FontWeight.SemiBold)
                vm.status["rssi"]?.takeIf { vm.online && it != "0" }?.let {
                    Text("  $it dBm", color = color, style = MaterialTheme.typography.labelMedium)
                }
            }
        }
    }
}

// ------------------------------------------------------------------ connection

@Composable
private fun ConnectionCard(vm: RobotViewModel) {
    SectionCard("Robot") {
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp), verticalAlignment = Alignment.CenterVertically) {
            OutlinedTextField(
                value = vm.ip,
                onValueChange = vm::updateIp,
                label = { Text("IP address") },
                singleLine = true,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
                modifier = Modifier.weight(1f)
            )
            Button(onClick = vm::findRobot, enabled = !vm.finding) {
                if (vm.finding) CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp)
                else Icon(Icons.Filled.Search, contentDescription = null, Modifier.size(18.dp))
                Spacer(Modifier.width(6.dp))
                Text("Find")
            }
        }
        Text(
            if (vm.status.isEmpty()) "Join the same Wi-Fi or hotspot as the robot, then tap Find."
            else "State: ${vm.robotState}   ·   ${vm.status["ip"] ?: vm.ip}   ·   up ${uptime(vm.status["up"])}",
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant
        )
    }
}

private fun uptime(ms: String?): String {
    val s = (ms?.toLongOrNull() ?: return "-") / 1000
    return if (s < 60) "${s}s" else if (s < 3600) "${s / 60}m ${s % 60}s" else "${s / 3600}h ${(s % 3600) / 60}m"
}

// ------------------------------------------------------------------ control mode

@Composable
private fun ModeCard(vm: RobotViewModel) {
    val st = vm.robotState
    val camera = st == "track" || st == "tag"
    val ctx = LocalContext.current
    SectionCard("Control mode") {
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
            FilterChip(selected = !camera && st != "beacon", onClick = { vm.sendState("manual") }, label = { Text("Manual") }, modifier = Modifier.weight(1f))
            FilterChip(selected = st == "track", onClick = { vm.sendState("yellow") }, label = { Text("Yellow") }, modifier = Modifier.weight(1f))
            FilterChip(selected = st == "tag", onClick = { vm.sendState("tag") }, label = { Text("AprilTag") }, modifier = Modifier.weight(1f))
        }
        FilterChip(selected = st == "beacon", onClick = { vm.sendState("ble") }, label = { Text("BLE beacons") }, modifier = Modifier.fillMaxWidth())
        Text(
            when (st) {
                "track" -> "Following the yellow square: the bigger it gets, the slower the tail; it stops when the square fills the view."
                "tag" -> "Reading AprilTags: ID 1 flap, 2 right, 3 left, 4 stop."
                "beacon" -> "BLE mode: select a destination to start experimental RSSI homing. Camera is off."
                else -> "Manual control from this app. Camera is off for lowest power."
            },
            style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant
        )
        if (camera && vm.ip.isNotBlank()) {
            val prefix=if (st=="tag") "tag" else "yellow"
            val mirror=vm.status[prefix+"mirror"]=="1"
            val flip=(vm.status[prefix+"flip"] ?: if (st=="tag") "1" else "0")=="1"
            Row(horizontalArrangement=Arrangement.spacedBy(8.dp),modifier=Modifier.fillMaxWidth()) {
                FilterChip(selected=mirror,enabled=!vm.busy,onClick={vm.setCameraOrientation(!mirror,flip)},label={Text("Mirror")},modifier=Modifier.weight(1f))
                FilterChip(selected=flip,enabled=!vm.busy,onClick={vm.setCameraOrientation(mirror,!flip)},label={Text("Flip vertically")},modifier=Modifier.weight(1f))
            }
            Button(
                onClick = { ctx.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("http://${vm.ip}/"))) },
                modifier = Modifier.fillMaxWidth()
            ) { Text("Open live video") }
        }
    }
}

@Composable
private fun BeaconCard(vm: RobotViewModel) {
    SectionCard("BLE destination") {
        OutlinedTextField(value = vm.beaconId, onValueChange = { vm.beaconId = it }, label = { Text("Beacon ID (1–16)") }, keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number))
        OutlinedTextField(value = vm.arrivalInput, onValueChange = { vm.arrivalInput = it }, label = { Text("Arrival RSSI (-100 to -20 dBm)") }, keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal))
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Button(onClick = vm::followBeacon) { Text("Swim to beacon") }
            OutlinedButton(onClick = { vm.sendState("ble") }) { Text("Stop swimming") }
        }
        OutlinedButton(onClick = vm::scanBeacons) { Text("Refresh beacons") }
        Text("${vm.status["homing"] ?: "idle"} · target ${vm.status["target"] ?: "-"}")
        Text(vm.beaconReadings, fontFamily = FontFamily.Monospace)
        Text("Readings: ID:RSSI:age(ms). Signal strength is not an accurate distance or heading. Calibrate the stopping threshold in your pool.", style = MaterialTheme.typography.bodySmall)
    }
}

// ------------------------------------------------------------------ states

@Composable
private fun StateCard(vm: RobotViewModel) {
    val st = vm.robotState
    SectionCard("Motion & power") {
        Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            StateTile("Flap", Icons.Filled.PlayArrow, st == "flap", Modifier.weight(1f)) { vm.sendState("flap") }
            StateTile("Standby", Icons.Filled.Pause, st == "standby", Modifier.weight(1f)) { vm.sendState("standby") }
        }
        Text("Manual Flap stops if this app disconnects or goes into the background.", style = MaterialTheme.typography.bodySmall)
        Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            StateTile("Sleep", Icons.Filled.Bedtime, st == "sleep", Modifier.weight(1f)) { vm.sendState("sleep") }
            StateTile("Wake", Icons.Filled.WbSunny, false, Modifier.weight(1f)) { vm.sendState("wake") }
        }
        if (vm.busy) {
            LinearProgressIndicator(Modifier.fillMaxWidth())
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(
                    "Reaching the robot. A sleeping robot only listens every poll interval...",
                    style = MaterialTheme.typography.bodySmall,
                    modifier = Modifier.weight(1f),
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
                TextButton(onClick = vm::cancelPending) { Text("Cancel") }
            }
        }
    }
}

@Composable
private fun StateTile(label: String, icon: ImageVector, selected: Boolean, modifier: Modifier, onClick: () -> Unit) {
    val cs = MaterialTheme.colorScheme
    Surface(
        onClick = onClick,
        modifier = modifier.height(92.dp),
        shape = RoundedCornerShape(24.dp),
        color = if (selected) cs.primary else cs.surfaceContainerHigh,
        contentColor = if (selected) cs.onPrimary else cs.onSurface
    ) {
        Column(Modifier.fillMaxSize(), verticalArrangement = Arrangement.Center, horizontalAlignment = Alignment.CenterHorizontally) {
            Icon(icon, contentDescription = null, Modifier.size(30.dp))
            Spacer(Modifier.height(4.dp))
            Text(label, fontWeight = FontWeight.SemiBold)
        }
    }
}

// ------------------------------------------------------------------ steering

@Composable
private fun SteeringCard(vm: RobotViewModel) {
    val b = vm.bias.roundToInt()
    SectionCard("Steering") {
        Text(
            when {
                b == 0 -> "Straight"
                b < 0 -> "Left  ${abs(b)}%"
                else -> "Right  $b%"
            },
            fontSize = 28.sp, fontWeight = FontWeight.Bold,
            color = MaterialTheme.colorScheme.primary,
            modifier = Modifier.fillMaxWidth(),
            textAlign = androidx.compose.ui.text.style.TextAlign.Center
        )
        Slider(
            value = vm.bias,
            onValueChange = { vm.bias = it },
            onValueChangeFinished = vm::commitBias,
            valueRange = -100f..100f
        )
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
            Text("◀ Left", style = MaterialTheme.typography.labelMedium)
            Text("Right ▶", style = MaterialTheme.typography.labelMedium)
        }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
            OutlinedButton(onClick = { vm.setBiasPreset(-50) }, Modifier.weight(1f)) { Text("Left") }
            OutlinedButton(onClick = { vm.setBiasPreset(0) }, Modifier.weight(1f)) { Text("Center") }
            OutlinedButton(onClick = { vm.setBiasPreset(50) }, Modifier.weight(1f)) { Text("Right") }
        }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
            Text("Bias works by", style = MaterialTheme.typography.bodyMedium)
            FilterChip(selected = !vm.ampMode, onClick = { vm.setMode(false) }, label = { Text("Stroke time") })
            FilterChip(selected = vm.ampMode, onClick = { vm.setMode(true) }, label = { Text("Strength") })
        }
    }
}

// ------------------------------------------------------------------ tuning

@Composable
private fun TuningCard(vm: RobotViewModel) {
    SectionCard("Flap tuning") {
        LabeledSlider("Strength", "${vm.strength.roundToInt()} %") {
            Slider(
                value = vm.strength, onValueChange = { vm.strength = it },
                onValueChangeFinished = vm::commitStrength, valueRange = 0f..100f
            )
        }
        LabeledSlider("Frequency", "%.1f Hz".format(vm.frequency)) {
            Slider(
                value = vm.frequency, onValueChange = { vm.frequency = (it * 10).roundToInt() / 10f },
                onValueChangeFinished = vm::commitFreq, valueRange = 0.5f..10f
            )
        }
    }
}

@Composable
private fun LabeledSlider(label: String, value: String, slider: @Composable () -> Unit) {
    Column {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
            Text(label, fontWeight = FontWeight.Medium)
            Text(value, color = MaterialTheme.colorScheme.primary, fontWeight = FontWeight.SemiBold)
        }
        slider()
    }
}

// ------------------------------------------------------------------ setup

@Composable
private fun SteeringSetupCard(vm: RobotViewModel) {
    SectionCard("Straight-swimming trim") {
        Text("Check left/right first, then adjust trim in small steps with steering centered. Balances the tail strokes in every mode.", style = MaterialTheme.typography.bodySmall)
        SwitchRow("Reverse left / right", "Applied on the fish when saved below", vm.flipBias, vm::updateFlip)
        LabeledSlider("Neutral trim", "${vm.trim.roundToInt()}") {
            Slider(value = vm.trim, onValueChange = vm::updateTrim, valueRange = -50f..50f, steps = 99, enabled = !vm.busy)
        }
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            Button(onClick = vm::saveSteering, enabled = !vm.busy) { Text("Apply & save") }
            OutlinedButton(onClick = { vm.updateTrim(0f) }, enabled = !vm.busy) { Text("Zero trim") }
        }
        Text("Applying stops swimming, centers steering and saves on the fish. New S3 firmware required.", style = MaterialTheme.typography.bodySmall)
    }
}

@Composable
private fun SetupCard(vm: RobotViewModel) {
    var open by rememberSaveable { mutableStateOf(false) }
    var confirmPortal by remember { mutableStateOf(false) }
    SectionCard("Setup", trailing = {
        TextButton(onClick = { open = !open }) {
            Text(if (open) "Hide" else "Show")
            Icon(if (open) Icons.Filled.KeyboardArrowUp else Icons.Filled.KeyboardArrowDown, contentDescription = null)
        }
    }) {
        if (open) {
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp), verticalAlignment = Alignment.CenterVertically) {
                OutlinedTextField(
                    value = vm.pollInput, onValueChange = { vm.pollInput = it.filter(Char::isDigit).take(4) },
                    label = { Text("Sleep poll (s)") }, singleLine = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    modifier = Modifier.weight(1f)
                )
                OutlinedButton(onClick = vm::savePoll) { Text("Set") }
            }
            Text(
                "Longer poll = less battery use while asleep, but Wake takes up to that long.",
                style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant
            )
            OutlinedTextField(
                value = vm.port, onValueChange = vm::updatePort, label = { Text("UDP port") }, singleLine = true,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number), modifier = Modifier.fillMaxWidth()
            )
            SwitchRow("Auto-refresh status", "Checks the robot every 4 s while the app is open", vm.autoRefresh, vm::updateAuto)
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp), modifier = Modifier.fillMaxWidth()) {
                Button(onClick = vm::saveToRobot, Modifier.weight(1f)) { Text("Save tuning") }
                OutlinedButton(onClick = { confirmPortal = true }, Modifier.weight(1f)) { Text("Wi-Fi portal") }
            }
            Text(
                "Save tuning stores strength, frequency, bias and poll on the robot so they survive power-off.",
                style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant
            )
        }
    }
    if (confirmPortal) {
        AlertDialog(
            onDismissRequest = { confirmPortal = false },
            title = { Text("Open Wi-Fi portal?") },
            text = {
                Text(
                    "The robot disconnects from this network and starts its own Wi-Fi \"Flapper-Setup\" " +
                        "(password flapper1234). Join it and open 192.168.4.1 to change networks."
                )
            },
            confirmButton = { TextButton(onClick = { confirmPortal = false; vm.openPortal() }) { Text("Open portal") } },
            dismissButton = { TextButton(onClick = { confirmPortal = false }) { Text("Cancel") } }
        )
    }
}

@Composable
private fun SwitchRow(title: String, subtitle: String, checked: Boolean, onChange: (Boolean) -> Unit) {
    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.weight(1f)) {
            Text(title, fontWeight = FontWeight.Medium)
            Text(subtitle, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        Switch(checked = checked, onCheckedChange = onChange)
    }
}

// ------------------------------------------------------------------ log

@Composable
private fun LogCard(vm: RobotViewModel) {
    var open by rememberSaveable { mutableStateOf(false) }
    SectionCard("Log", trailing = {
        TextButton(onClick = { open = !open }) { Text(if (open) "Hide" else "Show") }
    }) {
        if (open) {
            Text(
                if (vm.log.isEmpty()) "Nothing yet." else vm.log.takeLast(25).joinToString("\n"),
                fontFamily = FontFamily.Monospace, fontSize = 12.sp, lineHeight = 16.sp,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
        }
    }
}

// ------------------------------------------------------------------ shared

@Composable
private fun SectionCard(title: String, trailing: @Composable (() -> Unit)? = null, content: @Composable () -> Unit) {
    Card(
        shape = RoundedCornerShape(28.dp),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainer)
    ) {
        Column(Modifier.padding(18.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(
                    title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold,
                    modifier = Modifier.weight(1f)
                )
                trailing?.invoke()
            }
            content()
        }
    }
}
