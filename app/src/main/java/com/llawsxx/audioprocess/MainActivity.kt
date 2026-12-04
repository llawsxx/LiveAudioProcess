package com.llawsxx.audioprocess

import android.Manifest
import android.app.Activity
import android.app.ActivityManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.SharedPreferences
import android.content.pm.PackageManager
import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbManager
import android.net.ConnectivityManager
import android.net.wifi.WifiInfo
import android.net.wifi.WifiManager
import android.os.BatteryManager
import android.os.Debug
import android.os.Bundle
import android.os.Build
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.border
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.content.ContextCompat
import com.llawsxx.audioprocess.ui.theme.LiveAudioProcessTheme
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.net.Inet4Address
import java.net.NetworkInterface
import kotlin.math.roundToInt

private data class NetworkStatsSnapshot(
    val input: LongArray,
    val output: LongArray,
    val receive: LongArray,
    val transmit: LongArray,
    val inputClock: LongArray
)

private data class DeviceInfoSnapshot(
    val processMemoryMb: Int = 0,
    val totalMemoryMb: Int = 0,
    val currentMa: Int? = null,
    val powerMw: Int? = null,
    val temperatureC: Float? = null,
    val ips: List<String> = emptyList(),
    val wifiRssiDbm: Int? = null,
    val wifiSignalPercent: Int? = null,
    val wifiTxLinkSpeedMbps: Int? = null,
    val wifiRxLinkSpeedMbps: Int? = null,
    val wifiBand: String? = null,
    val wifiStandard: String? = null
)

private fun wifiBandLabel(frequencyMhz: Int?): String? {
    val f = frequencyMhz ?: return null
    if (f <= 0) return null
    val band = when {
        f in 2400..2500 -> "2.4 GHz"
        f in 4900..5895 -> "5 GHz"
        f in 5925..7125 -> "6 GHz"
        else -> null
    }
    return if (band != null) "$band · $f MHz" else "$f MHz"
}

private fun wifiStandardLabel(standard: Int): String = when (standard) {
    1 -> "Legacy"
    4 -> "802.11n · Wi-Fi 4"
    5 -> "802.11ac · Wi-Fi 5"
    6 -> "802.11ax · Wi-Fi 6"
    7 -> "802.11ad"
    8 -> "802.11be · Wi-Fi 7"
    else -> "未知"
}

@Suppress("DEPRECATION")
private fun readDeviceInfo(context: Context): DeviceInfoSnapshot {
    val activity = context.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
    val memory = ActivityManager.MemoryInfo().also(activity::getMemoryInfo)
    val processMemory = Debug.MemoryInfo().also { Debug.getMemoryInfo(it) }
    val batteryManager = context.getSystemService(Context.BATTERY_SERVICE) as BatteryManager
    val battery = context.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
    val propertyCurrent = runCatching {
        batteryManager.getIntProperty(BatteryManager.BATTERY_PROPERTY_CURRENT_NOW)
    }.getOrDefault(Int.MIN_VALUE)
    val currentMicroAmps = propertyCurrent.takeUnless { it == Int.MIN_VALUE || it == 0 }
        ?: battery?.getIntExtra("current_now", Int.MIN_VALUE)?.takeUnless { it == Int.MIN_VALUE || it == 0 }
    val voltageMv = battery?.getIntExtra(BatteryManager.EXTRA_VOLTAGE, 0)?.takeIf { it > 0 }
    val temp = battery?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Int.MIN_VALUE)
        ?.takeUnless { it == Int.MIN_VALUE }
        ?.div(10f)
    val currentMa = currentMicroAmps?.let { kotlin.math.abs(it) / 1000 }
    val powerMw = if (currentMicroAmps != null && voltageMv != null) {
        (kotlin.math.abs(currentMicroAmps.toLong()) * voltageMv / 1_000_000L).toInt()
    } else null
    val ips = runCatching {
        NetworkInterface.getNetworkInterfaces().asSequence().toList().flatMap { iface ->
            if (!iface.isUp || iface.isLoopback) emptyList()
            else iface.inetAddresses.toList().filterIsInstance<Inet4Address>()
                .filterNot { it.isLoopbackAddress }
                .map { it.hostAddress }
        }.distinct().sorted()
    }.getOrDefault(emptyList())
    var wifiRssiDbm: Int? = null
    var wifiSignalPercent: Int? = null
    var wifiTxLinkSpeedMbps: Int? = null
    var wifiRxLinkSpeedMbps: Int? = null
    var wifiBand: String? = null
    var wifiStandard: String? = null
    runCatching {
        val wifiManager = context.applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
        val wifiInfo: WifiInfo? = if (Build.VERSION.SDK_INT >= 29) {
            val connectivity = context.getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager
            val capabilities = connectivity.activeNetwork?.let { connectivity.getNetworkCapabilities(it) }
            capabilities?.transportInfo as? WifiInfo
        } else {
            wifiManager.connectionInfo
        }
        val info = wifiInfo ?: return@runCatching
        val rssi = info.rssi.takeIf { it != -127 && it != 0 }
        wifiRssiDbm = rssi
        if (rssi != null) {
            wifiSignalPercent = if (Build.VERSION.SDK_INT >= 30) {
                val maxLevel = wifiManager.maxSignalLevel.coerceAtLeast(1)
                wifiManager.calculateSignalLevel(rssi) * 100 / maxLevel
            } else {
                WifiManager.calculateSignalLevel(rssi, 100)
            }
        }
        val txSpeed = if (Build.VERSION.SDK_INT >= 29) info.txLinkSpeedMbps else info.linkSpeed
        wifiTxLinkSpeedMbps = txSpeed.takeIf { it > 0 }
        if (Build.VERSION.SDK_INT >= 29) wifiRxLinkSpeedMbps = info.rxLinkSpeedMbps.takeIf { it > 0 }
        wifiBand = wifiBandLabel(info.frequency)
        if (Build.VERSION.SDK_INT >= 30) wifiStandard = wifiStandardLabel(info.wifiStandard)
    }
    return DeviceInfoSnapshot(
        processMemoryMb = (processMemory.totalPss / 1024f).roundToInt(),
        totalMemoryMb = ((memory.totalMem - memory.availMem) / (1024L * 1024L)).toInt(),
        currentMa = currentMa,
        powerMw = powerMw,
        temperatureC = temp,
        ips = ips,
        wifiRssiDbm = wifiRssiDbm,
        wifiSignalPercent = wifiSignalPercent,
        wifiTxLinkSpeedMbps = wifiTxLinkSpeedMbps,
        wifiRxLinkSpeedMbps = wifiRxLinkSpeedMbps,
        wifiBand = wifiBand,
        wifiStandard = wifiStandard
    )
}

class MainActivity : ComponentActivity() {
    private val usbPermissionAction = "com.llawsxx.audioprocess.USB_AUDIO_PERMISSION"
    private var usbPermissionCallback: ((Boolean) -> Unit)? = null
    private val usbPermissionReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (intent.action != usbPermissionAction) return
            val granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)
            val callback = usbPermissionCallback
            usbPermissionCallback = null
            callback?.invoke(granted)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val filter = IntentFilter(usbPermissionAction)
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(usbPermissionReceiver, filter, RECEIVER_NOT_EXPORTED)
        } else {
            @Suppress("DEPRECATION")
            registerReceiver(usbPermissionReceiver, filter)
        }
        setContent { LiveAudioProcessTheme { LiveAudioProcessApp() } }
    }

    override fun onDestroy() {
        usbPermissionCallback = null
        runCatching { unregisterReceiver(usbPermissionReceiver) }
        super.onDestroy()
    }

    fun requestUsbAudioPermission(deviceKey: String = USB_HOST_DEVICE_AUTO, onResult: (Boolean) -> Unit) {
        val usbManager = getSystemService(Context.USB_SERVICE) as UsbManager
        val device = findUsbAudioDevice(usbManager, deviceKey)
        if (device == null) {
            // Keep the user's USB route selection even while no device is
            // connected; AudioEngine will fall back to the system route and
            // retry automatically when a device is attached.
            onResult(true)
            return
        }
        if (usbManager.hasPermission(device)) {
            onResult(true)
            return
        }
        if (usbPermissionCallback != null) {
            onResult(false)
            return
        }
        usbPermissionCallback = onResult
        val flags = PendingIntent.FLAG_UPDATE_CURRENT or
            if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0
        val permissionIntent = PendingIntent.getBroadcast(
            this, 0, Intent(usbPermissionAction).setPackage(packageName), flags
        )
        runCatching { usbManager.requestPermission(device, permissionIntent) }.onFailure {
            usbPermissionCallback = null
            onResult(false)
        }
    }

    fun hasUsbAudioDevice(deviceKey: String = USB_HOST_DEVICE_AUTO): Boolean {
        val usbManager = getSystemService(Context.USB_SERVICE) as UsbManager
        return findUsbAudioDevice(usbManager, deviceKey) != null
    }

    fun requestUsbAudioPermissions(deviceKeys: List<String>, onResult: (Boolean) -> Unit) {
        val keys = deviceKeys.distinct()
        fun requestNext(index: Int) {
            if (index >= keys.size) {
                onResult(true)
                return
            }
            requestUsbAudioPermission(keys[index]) { granted ->
                if (granted) requestNext(index + 1) else onResult(false)
            }
        }
        requestNext(0)
    }
}

private val Ink = Color(0xFF101417)
private val Panel = Color(0xFF182126)
private val PanelRaised = Color(0xFF202D33)
private val Muted = Color(0xFF8EA0A8)
private val Teal = Color(0xFF43D5C1)
private val Amber = Color(0xFFFFC857)
private val Red = Color(0xFFFF6B6B)
private val UsbBurstPacketOptions = listOf(1, 2, 4, 8, 16, 24, 32, 48, 64, 128)
private val ToneMusicNames = listOf(
    "贝多芬《欢乐颂》",
    "贝多芬《致爱丽丝》",
    "莫扎特《土耳其进行曲》",
    "帕赫贝尔《卡农》",
    "莫扎特《小星星变奏曲》主题",
    "皮尔庞特《铃儿响叮当》"
)
@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun LiveAudioProcessApp() {
    val context = LocalContext.current
    val activity = context as? Activity
    val engine = remember { AudioEngineStore.get(context.applicationContext) }
    val prefs = remember { context.getSharedPreferences("audioprocess_settings", android.content.Context.MODE_PRIVATE) }
    var screenAlwaysOn by remember { mutableStateOf(prefs.getBoolean("screenAlwaysOn", false)) }
    var running by remember { mutableStateOf(false) }
    var recording by remember { mutableStateOf(false) }
    var dryRecordingBitDepth by remember { mutableIntStateOf(prefs.getInt("dryRecordingBitDepth", prefs.getInt("recordingBitDepth", 16)).takeIf { it == 16 || it == 24 || it == 32 } ?: 16) }
    var wetRecordingBitDepth by remember { mutableIntStateOf(prefs.getInt("wetRecordingBitDepth", prefs.getInt("recordingBitDepth", 16)).takeIf { it == 16 || it == 24 || it == 32 } ?: 16) }
    var input by remember { mutableStateOf(runCatching { InputSource.valueOf(prefs.getString("input", InputSource.BUILT_IN.name)!!) }.getOrDefault(InputSource.BUILT_IN)) }
    var builtInMicSource by remember { mutableStateOf(BuiltInMicSource.fromName(prefs.getString("builtInMicSource", null), Build.VERSION.SDK_INT)) }
    var inputClockCorrectionEnabled by remember { mutableStateOf(prefs.getBoolean("inputClockCorrectionEnabled", true)) }
    var channelPair by remember { mutableIntStateOf(prefs.getInt("channelPair", 0)) }
    var output by remember {
        val saved = runCatching { OutputSource.valueOf(prefs.getString("output", OutputSource.SPEAKER.name)!!) }
            .getOrDefault(OutputSource.SPEAKER)
        mutableStateOf(saved.let { if (it == OutputSource.WIFI || (input == InputSource.TEST_TONE && it == OutputSource.NONE)) OutputSource.SPEAKER else it })
    }
    var wifiOutputEnabled by remember { mutableStateOf(input != InputSource.WIFI && prefs.getBoolean("wifiOutputEnabled", prefs.getString("output", "") == OutputSource.WIFI.name)) }
    var rate by remember { mutableIntStateOf(prefs.getInt("rate", 48_000)) }
    var outputRate by remember { mutableIntStateOf(prefs.getInt("outputRate", prefs.getInt("usbOutputRate", rate)).takeIf { it == 44_100 || it == 48_000 || it == 96_000 } ?: rate) }
    var buffer by remember { mutableIntStateOf(prefs.getInt("buffer", 256)) }
    var inputLevelL by remember { mutableFloatStateOf(0.08f) }; var inputLevelR by remember { mutableFloatStateOf(0.08f) }
    var outputLevelL by remember { mutableFloatStateOf(0.05f) }; var outputLevelR by remember { mutableFloatStateOf(0.05f) }
    var systemOutputVolumePercent by remember { mutableIntStateOf(engine.systemVolumePercent()) }
    var usbOutputVolumePercent by remember { mutableIntStateOf(prefs.getInt("usbOutputVolumePercent", prefs.getInt("outputVolumePercent", 100)).coerceIn(0, 100)) }
    var usbOutputHostActive by remember { mutableStateOf(engine.usbOutputHostActive) }
    val usesUsbHostVolume = output == OutputSource.USB && (!running || usbOutputHostActive)
    val outputVolumePercent = if (usesUsbHostVolume) usbOutputVolumePercent else systemOutputVolumePercent
    var inputPeakL by remember { mutableFloatStateOf(0f) }; var inputPeakR by remember { mutableFloatStateOf(0f) }
    var outputPeakL by remember { mutableFloatStateOf(0f) }; var outputPeakR by remember { mutableFloatStateOf(0f) }
    var waveformData by remember { mutableStateOf(FloatArray(2048)) }
    var toneWaveform by remember { mutableIntStateOf(prefs.getInt("toneWaveform", 0).coerceIn(0, 8)) }
    val wavScope = rememberCoroutineScope()
    var wavLoading by remember { mutableStateOf(false) }
    var wavError by remember { mutableStateOf<String?>(null) }
    var wavPlayback by remember { mutableStateOf(engine.wavPlaybackState()) }
    val wavPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null && !wavLoading) wavScope.launch {
            wavLoading = true
            wavError = null
            try {
                engine.loadWav(uri)
                toneWaveform = 8
                wavPlayback = engine.wavPlaybackState()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                wavError = error.message ?: "载入 WAV 文件失败"
            } finally {
                wavLoading = false
            }
        }
    }
    var toneMusic by remember { mutableIntStateOf(prefs.getInt("toneMusic", 0).coerceIn(ToneMusicNames.indices)) }
    var showWaveforms by remember { mutableStateOf(prefs.getBoolean("showWaveforms", false)) }
    var showLevelMeters by remember { mutableStateOf(prefs.getBoolean("showLevelMeters", true)) }
    var toneChannels by remember { mutableIntStateOf(prefs.getInt("toneChannels", 0).coerceIn(0, 2)) }
    var toneFrequency by remember { mutableFloatStateOf(prefs.getFloat("toneFrequency", 1000f).coerceIn(1f, 20000f)) }
    var toneFrequency2 by remember { mutableFloatStateOf(prefs.getFloat("toneFrequency2", 20000f).coerceIn(1f, 20000f)) }
    var toneDurationSeconds by remember { mutableFloatStateOf(prefs.getFloat("toneDurationSeconds", 10f).coerceIn(1f, 60f)) }
    var toneClickIntervalMs by remember { mutableFloatStateOf(prefs.getFloat("toneClickIntervalMs", 1000f).coerceIn(50f, 5000f)) }
    var toneLevelDb by remember { mutableIntStateOf(prefs.getInt("toneLevelDb", -12).coerceIn(-60, 0)) }
    var effects by remember { mutableStateOf(EffectSettings.load(prefs)) }
    // Keep the processing chain on its own page while preserving the
    // selection across activity recreation.
    var currentPage by remember { mutableIntStateOf(prefs.getInt("mainPage", 0).coerceIn(0, 3)) }
    val consoleScrollState = rememberScrollState()
    val processingScrollState = rememberScrollState()
    val logScrollState = rememberScrollState()
    var limiterGain by remember { mutableFloatStateOf(1f) }
    var limiterReleaseMs by remember { mutableFloatStateOf(effects.limiterRelease) }
    var loudnessBaseGain by remember { mutableFloatStateOf(1f) }
    var loudnessPeakGain by remember { mutableFloatStateOf(1f) }
    var peakNormalizationBaseGain by remember { mutableFloatStateOf(1f) }
    var peakNormalizationProtectionGain by remember { mutableFloatStateOf(1f) }
    val legacyWifiHost = prefs.getString("wifiHost", "192.168.1.2") ?: "192.168.1.2"
    val legacyWifiPort = prefs.getString("wifiPort", "40100") ?: "40100"
    var wifiSendHost by remember { mutableStateOf(prefs.getString("wifiSendHost", legacyWifiHost) ?: legacyWifiHost) }
    var wifiSendPort by remember { mutableStateOf(prefs.getString("wifiSendPort", legacyWifiPort) ?: legacyWifiPort) }
    var wifiReceiveHost by remember { mutableStateOf(prefs.getString("wifiReceiveHost", if (input == InputSource.WIFI) legacyWifiHost else "0.0.0.0") ?: "0.0.0.0") }
    var wifiReceivePort by remember { mutableStateOf(prefs.getString("wifiReceivePort", legacyWifiPort) ?: legacyWifiPort) }
    var wifiMinBuffer by remember { mutableStateOf(prefs.getString("wifiMinBuffer", "0") ?: "0") }; var wifiMaxBuffer by remember { mutableStateOf(prefs.getString("wifiMaxBuffer", "200") ?: "200") }
    var wifiMaxHold by remember { mutableStateOf(prefs.getInt("wifiMaxHoldMs", 1000).coerceIn(0, 60_000).toString()) }; var wifiActive by remember { mutableStateOf(false) }
    var wifiInputTimeout by remember { mutableStateOf(prefs.getString("wifiInputTimeout", "1.0") ?: "1.0") }
    var wifiClockCorrectionEnabled by remember { mutableStateOf(prefs.getBoolean("wifiClockCorrectionEnabled", false)) }
    var wifiClockCorrectionPpm by remember { mutableIntStateOf(prefs.getInt("wifiClockCorrectionPpm", 100).coerceIn(1, 200)) }
    var wifiLowLatencyEnabled by remember { mutableStateOf(prefs.getBoolean("wifiLowLatencyEnabled", false)) }
    var wifiQosEnabled by remember { mutableStateOf(prefs.getBoolean("wifiQosEnabled", false)) }
    var wifiRetransmitEnabled by remember { mutableStateOf(prefs.getBoolean("wifiRetransmitEnabled", true)) }
    var wifiDynamicBufferEnabled by remember { mutableStateOf(prefs.getBoolean("wifiDynamicBufferEnabled", true)) }
    var wifiManualBufferBias by remember { mutableFloatStateOf((prefs.getInt("wifiManualBufferBiasPermille", 500).coerceIn(0, 1000)) / 1000f) }
    var wifiTransport by remember { mutableIntStateOf(prefs.getInt("wifiTransport", 0).coerceIn(0, 1)) }
    var wifiCodec by remember { mutableIntStateOf(prefs.getInt("wifiCodec", 0).coerceIn(0, 2)) }
    var wifiOpusFrameMs by remember { mutableIntStateOf(prefs.getInt("wifiOpusFrameMs", 20).let { if (it in listOf(5, 10, 20, 40, 60)) it else 20 }) }
    var wifiOpusProfile by remember { mutableIntStateOf(prefs.getInt("wifiOpusProfile", 0).coerceIn(0, 2)) }
    var wifiAacBitrate by remember { mutableIntStateOf(prefs.getInt("wifiAacBitrate", 128_000).takeIf { it in WifiAacBitrates } ?: 128_000) }
    var wifiPacketDuration by remember {
        val savedPacketMs = runCatching { prefs.getInt("wifiPacketDurationMs", 20) }
            .getOrElse { prefs.getString("wifiPacketDurationMs", "20")?.toIntOrNull() ?: 20 }
        mutableStateOf(savedPacketMs.coerceIn(1, 100).toString())
    }
    var usbMaxBuffer by remember { mutableStateOf(prefs.getInt("usbMaxBuffer", 50).toString()) }
    var usbInputBufferMaxMs by remember { mutableStateOf(prefs.getInt("usbInputBufferMaxMs", 20).coerceIn(5, 200).toString()) }
    var usbInputBitDepth by remember { mutableIntStateOf(prefs.getInt("usbInputBitDepth", prefs.getInt("usbBitDepth", 16)).takeIf { it == 16 || it == 24 || it == 32 } ?: 16) }
    var usbOutputBitDepth by remember { mutableIntStateOf(prefs.getInt("usbOutputBitDepth", prefs.getInt("usbBitDepth", 16)).takeIf { it == 16 || it == 24 || it == 32 } ?: 16) }
    var usbOutputDitherEnabled by remember { mutableStateOf(prefs.getBoolean("usbOutputDitherEnabled", true)) }
    var systemInputDeviceKey by remember { mutableStateOf(prefs.getString("systemInputDeviceKey", SYSTEM_DEVICE_BUILTIN_INPUT) ?: SYSTEM_DEVICE_BUILTIN_INPUT) }
    var systemOutputDeviceKey by remember { mutableStateOf(prefs.getString("systemOutputDeviceKey", SYSTEM_DEVICE_BUILTIN_OUTPUT) ?: SYSTEM_DEVICE_BUILTIN_OUTPUT) }
    val savedUsbDevices = remember {
        UsbHostDeviceSelection.restore(
            prefs.getString("usbInputDeviceKey", null), prefs.getString("usbOutputDeviceKey", null),
            prefs.getString("usbHostDeviceKey", null)
        )
    }
    var usbInputDeviceKey by remember { mutableStateOf(savedUsbDevices.inputKey) }
    var usbOutputDeviceKey by remember { mutableStateOf(savedUsbDevices.outputKey) }
    var deviceChoicesEpoch by remember { mutableIntStateOf(0) }
    val legacyUsbBurstPackets = prefs.getInt("usbBurstPackets", 8)
    var usbInputBurstPackets by remember {
        mutableIntStateOf(prefs.getInt("usbInputBurstPackets", legacyUsbBurstPackets).takeIf { it in UsbBurstPacketOptions } ?: 8)
    }
    var usbOutputBurstPackets by remember {
        mutableIntStateOf(prefs.getInt("usbOutputBurstPackets", legacyUsbBurstPackets).takeIf { it in UsbBurstPacketOptions } ?: 8)
    }
    var usbStats by remember { mutableStateOf(LongArray(18)) }
    var inputInfo by remember { mutableStateOf(LongArray(15)) }
    var inputClockInfo by remember { mutableStateOf(LongArray(9)) }
    var outputInfo by remember { mutableStateOf(LongArray(16)) }
    var wifiReceiveStats by remember { mutableStateOf(LongArray(10)) }
    var wifiTransmitStats by remember { mutableStateOf(LongArray(7)) }
    var nativeLogs by remember { mutableStateOf(emptyList<String>()) }
    var deviceInfo by remember { mutableStateOf(DeviceInfoSnapshot()) }
    var systemInputBufferMaxMs by remember { mutableStateOf(prefs.getInt("systemInputBufferMaxMs", 20).coerceIn(5, 200).toString()) }
    val legacySystemOutputBufferMs = if (prefs.contains("systemOutputBufferBursts")) {
        (prefs.getInt("systemOutputBufferBursts", 4) * 2).coerceIn(5, 200)
    } else 40
    var systemOutputBufferMaxMs by remember {
        mutableStateOf(prefs.getInt("systemOutputBufferMaxMs", legacySystemOutputBufferMs).coerceIn(5, 200).toString())
    }
    var routeNotice by remember { mutableStateOf<String?>(null) }
    var displayedEngineNotice by remember { mutableStateOf<String?>(null) }
    var elapsed by remember { mutableIntStateOf(0) }
    var hasPermission by remember { mutableStateOf(ContextCompat.checkSelfPermission(context, Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) }
    var pendingBluetoothOutput by remember { mutableStateOf<OutputSource?>(null) }
    val systemInputDevices = remember(deviceChoicesEpoch) { engine.availableSystemInputDevices() }
    val systemOutputDevices = remember(deviceChoicesEpoch) { engine.availableSystemOutputDevices() }
    val usbHostDevices = remember(deviceChoicesEpoch) { engine.availableUsbHostDevices() }
    val channelPairs = remember(input, usbInputDeviceKey, deviceChoicesEpoch) { if (input == InputSource.USB) engine.availableInputPairs() else listOf(ChannelPair(0, "Mono / Mic")) }
    val permissionLauncher = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { hasPermission = it }
    val bluetoothPermissionLauncher = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { granted -> if (granted) pendingBluetoothOutput?.let { output = it }; pendingBluetoothOutput = null }
    DisposableEffect(activity, screenAlwaysOn) {
        activity?.window?.let { window ->
            if (screenAlwaysOn) window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
            else window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        }
        onDispose {
            if (screenAlwaysOn) activity?.window?.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        }
    }
    DisposableEffect(engine) { onDispose { } }
    LaunchedEffect(Unit) {
        var lastInputChoices = emptyList<AudioDeviceChoice>()
        var lastOutputChoices = emptyList<AudioDeviceChoice>()
        var lastUsbChoices = emptyList<AudioDeviceChoice>()
        while (true) {
            val currentInputChoices = engine.availableSystemInputDevices()
            val currentOutputChoices = engine.availableSystemOutputDevices()
            val currentUsbChoices = engine.availableUsbHostDevices()
            if (currentInputChoices != lastInputChoices || currentOutputChoices != lastOutputChoices || currentUsbChoices != lastUsbChoices) {
                lastInputChoices = currentInputChoices
                lastOutputChoices = currentOutputChoices
                lastUsbChoices = currentUsbChoices
                deviceChoicesEpoch++
            }
            running = engine.isRunning
            recording = engine.isRecording
            if (running && !engine.deviceSwitchInProgress &&
                engine.routeNotice?.startsWith("设备切换失败，已恢复") == true &&
                (systemInputDeviceKey != engine.systemInputDeviceKey ||
                    systemOutputDeviceKey != engine.systemOutputDeviceKey ||
                    usbInputDeviceKey != engine.usbInputDeviceKey || usbOutputDeviceKey != engine.usbOutputDeviceKey)) {
                systemInputDeviceKey = engine.systemInputDeviceKey
                systemOutputDeviceKey = engine.systemOutputDeviceKey
                usbInputDeviceKey = engine.usbInputDeviceKey
                usbOutputDeviceKey = engine.usbOutputDeviceKey
                prefs.edit()
                    .putString("systemInputDeviceKey", systemInputDeviceKey)
                    .putString("systemOutputDeviceKey", systemOutputDeviceKey)
                    .putString("usbInputDeviceKey", usbInputDeviceKey)
                    .putString("usbOutputDeviceKey", usbOutputDeviceKey)
                    .apply()
            }
            val actualUsbOutputHostActive = engine.usbOutputHostActive
            if (usbOutputHostActive && !actualUsbOutputHostActive && output == OutputSource.USB)
                systemOutputVolumePercent = engine.systemVolumePercent()
            usbOutputHostActive = actualUsbOutputHostActive
            val currentlyUsesUsbHostVolume = output == OutputSource.USB &&
                (!running || actualUsbOutputHostActive)
            if (!currentlyUsesUsbHostVolume && currentPage == 0 &&
                !consoleScrollState.isScrollInProgress) {
                val actualSystemVolumePercent = engine.systemVolumePercent()
                if (systemOutputVolumePercent != actualSystemVolumePercent) {
                    systemOutputVolumePercent = actualSystemVolumePercent
                    if (output != OutputSource.USB)
                        engine.outputVolumePercent = actualSystemVolumePercent
                }
            }
            val engineNotice = engine.routeNotice ?: engine.lastError
            if (!engineNotice.isNullOrBlank()) {
                routeNotice = engineNotice
                displayedEngineNotice = engineNotice
            } else if (displayedEngineNotice != null) {
                // Clear an engine-owned message when its corresponding engine
                // condition has recovered, without erasing a UI-owned notice.
                if (routeNotice == displayedEngineNotice) routeNotice = null
                displayedEngineNotice = null
            }
            delay(100)
        }
    }
    LaunchedEffect(currentPage) {
        if (currentPage != 2) return@LaunchedEffect
        while (true) {
            nativeLogs = if (NativeAudio.available) NativeAudio.logs().toList() else emptyList()
            delay(500)
        }
    }
    LaunchedEffect(currentPage) {
        if (currentPage != 3) return@LaunchedEffect
        while (true) {
            deviceInfo = withContext(Dispatchers.Default) { readDeviceInfo(context) }
            delay(1000)
        }
    }
    LaunchedEffect(recording) { while (recording) { delay(1000); elapsed++ } }
    LaunchedEffect(currentPage, input, toneWaveform) {
        if (currentPage != 0 || input != InputSource.TEST_TONE || toneWaveform != 8) return@LaunchedEffect
        while (true) {
            wavPlayback = withContext(Dispatchers.Default) { engine.wavPlaybackState() }
            delay(100)
        }
    }
    LaunchedEffect(running, showWaveforms, currentPage) {
        if (currentPage != 0) return@LaunchedEffect
        if (!running) return@LaunchedEffect
        while (running && NativeAudio.available) {
            if (consoleScrollState.isScrollInProgress) {
                delay(100)
                continue
            }
            val (levels, latestWaveform) = withContext(Dispatchers.Default) {
                NativeAudio.levels() to if (showWaveforms) NativeAudio.waveform() else null
            }
            if (levels.size >= 4) {
                inputLevelL = levels[0]
                inputLevelR = levels[1]
                outputLevelL = levels[2]
                outputLevelR = levels[3]
            }
            if (levels.size >= 6) {
                limiterGain = levels[4]
                limiterReleaseMs = levels[5]
            }
            if (levels.size >= 10) {
                inputPeakL = levels[6]
                inputPeakR = levels[7]
                outputPeakL = levels[8]
                outputPeakR = levels[9]
            }
            if (levels.size >= 13) {
                loudnessBaseGain = levels[11]
                loudnessPeakGain = levels[12]
            }
            if (levels.size >= 15) {
                peakNormalizationBaseGain = levels[13]
                peakNormalizationProtectionGain = levels[14]
            }
            if (latestWaveform != null) waveformData = latestWaveform
            delay(100)
        }
    }
    LaunchedEffect(running, input, currentPage) {
        if (!running) {
            inputInfo = LongArray(15)
            inputClockInfo = LongArray(9)
            outputInfo = LongArray(16)
            wifiReceiveStats = LongArray(10)
            wifiTransmitStats = LongArray(7)
        }
        if (!running || currentPage != 0) return@LaunchedEffect
        while (running && NativeAudio.available) {
            if (consoleScrollState.isScrollInProgress) {
                delay(100)
                continue
            }
            val latestNetworkStats = withContext(Dispatchers.Default) {
                    NetworkStatsSnapshot(
                        NativeAudio.inputInfo(),
                        NativeAudio.outputInfo(),
                        if (input == InputSource.WIFI) NativeAudio.networkReceiveStats() else LongArray(10),
                        if (wifiOutputEnabled && input != InputSource.WIFI) NativeAudio.networkTransmitStats() else LongArray(7),
                        NativeAudio.inputClockInfo()
                    )
                }
            if (!inputInfo.contentEquals(latestNetworkStats.input)) inputInfo = latestNetworkStats.input
            if (!outputInfo.contentEquals(latestNetworkStats.output)) outputInfo = latestNetworkStats.output
            if (!inputClockInfo.contentEquals(latestNetworkStats.inputClock)) inputClockInfo = latestNetworkStats.inputClock
            if (!wifiReceiveStats.contentEquals(latestNetworkStats.receive))
                wifiReceiveStats = latestNetworkStats.receive
            if (!wifiTransmitStats.contentEquals(latestNetworkStats.transmit))
                wifiTransmitStats = latestNetworkStats.transmit
            delay(500)
        }
    }
    LaunchedEffect(running, input, output, currentPage) {
        if (!running || currentPage != 0 || (input != InputSource.USB && output != OutputSource.USB)) {
            usbStats = LongArray(18)
            return@LaunchedEffect
        }
        while (running && NativeAudio.available) {
            if (consoleScrollState.isScrollInProgress) {
                delay(100)
                continue
            }
            val latestUsbStats = withContext(Dispatchers.Default) { NativeAudio.usbStats() }
            if (!usbStats.contentEquals(latestUsbStats)) usbStats = latestUsbStats
            delay(500)
        }
    }
    fun configureWifiForCurrentRoute(): Boolean = when {
        input == InputSource.WIFI -> engine.configureNetwork(2, wifiTransport, wifiCodec, wifiAacBitrate, wifiReceiveHost, wifiReceivePort.toIntOrNull() ?: 40100, wifiPacketDuration.toIntOrNull()?.coerceIn(1, 100) ?: 20, wifiMinBuffer.toIntOrNull()?.coerceIn(0, 200) ?: 0, wifiMaxBuffer.toIntOrNull()?.coerceIn(50, 1000) ?: 200, wifiMaxHold.toIntOrNull()?.coerceIn(0, 60_000) ?: 1000)
        wifiOutputEnabled -> engine.configureNetwork(1, wifiTransport, wifiCodec, wifiAacBitrate, wifiSendHost, wifiSendPort.toIntOrNull() ?: 40100, wifiPacketDuration.toIntOrNull()?.coerceIn(1, 100) ?: 20, 0, 50, 1000)
        else -> { engine.clearNetwork(); false }
    }
    fun syncEngine() { val inputBufferMaxMs = (systemInputBufferMaxMs.toIntOrNull() ?: 20).coerceIn(5, 200); val outputBufferMaxMs = (systemOutputBufferMaxMs.toIntOrNull() ?: 40).coerceIn(5, 200); val usbInputMaxMs = (usbInputBufferMaxMs.toIntOrNull() ?: 20).coerceIn(5, 200); engine.configureAudioFormat(rate, outputRate, usbInputBitDepth, usbOutputBitDepth); engine.configureDeviceSelection(systemInputDeviceKey, systemOutputDeviceKey, usbInputDeviceKey, usbOutputDeviceKey); engine.bufferFrames = buffer; engine.wifiClockCorrectionEnabled = wifiClockCorrectionEnabled; engine.wifiQosEnabled = wifiQosEnabled; engine.wifiRetransmitEnabled = wifiRetransmitEnabled; engine.wifiDynamicBufferEnabled = wifiDynamicBufferEnabled; engine.wifiManualBufferBias = wifiManualBufferBias; engine.wifiOpusFrameMs = wifiOpusFrameMs; engine.wifiOpusProfile = wifiOpusProfile; engine.configureSystemOutputBuffer(outputBufferMaxMs); engine.configureSystemInputBuffer(inputBufferMaxMs); engine.configureUsbInputBuffer(usbInputMaxMs); engine.applyEffects(effects); engine.wifiInputTimeoutMs = ((wifiInputTimeout.toFloatOrNull() ?: 1f) * 1000f).toInt().coerceIn(100, 60_000); engine.updateRouting(input, output, channelPair); effects.save(prefs); prefs.edit().putInt("rate", rate).putInt("outputRate", outputRate).putInt("usbInputBitDepth", usbInputBitDepth).putInt("usbOutputBitDepth", usbOutputBitDepth).putInt("buffer", buffer).putInt("systemOutputBufferMaxMs", outputBufferMaxMs).putInt("systemInputBufferMaxMs", inputBufferMaxMs).putInt("usbInputBufferMaxMs", usbInputMaxMs).putInt("channelPair", channelPair).putString("input", input.name).putString("output", output.name).putString("systemInputDeviceKey", systemInputDeviceKey).putString("systemOutputDeviceKey", systemOutputDeviceKey).putString("usbInputDeviceKey", usbInputDeviceKey).putString("usbOutputDeviceKey", usbOutputDeviceKey).putBoolean("wifiOutputEnabled", wifiOutputEnabled).putBoolean("wifiClockCorrectionEnabled", wifiClockCorrectionEnabled).putBoolean("wifiDynamicBufferEnabled", wifiDynamicBufferEnabled).putBoolean("wifiRetransmitEnabled", wifiRetransmitEnabled).putInt("wifiManualBufferBiasPermille", (wifiManualBufferBias * 1000f).roundToInt()).putBoolean("wifiActive", wifiActive).apply() }
    LaunchedEffect(input, channelPair, output, wifiOutputEnabled, wifiClockCorrectionEnabled, wifiCodec, wifiOpusFrameMs, wifiOpusProfile, rate, outputRate, usbInputBitDepth, usbOutputBitDepth, buffer) {
        syncEngine()
        if (input == InputSource.WIFI || wifiOutputEnabled) wifiActive = configureWifiForCurrentRoute()
        else { engine.clearNetwork(); wifiActive = false }
        engine.refreshNativeParameters()
    }
    LaunchedEffect(effects) {
        engine.applyEffects(effects)
        engine.refreshNativeParameters()
        effects.save(prefs)
    }
    LaunchedEffect(wifiDynamicBufferEnabled, wifiManualBufferBias) {
        engine.configureWifiBufferTarget(wifiDynamicBufferEnabled, wifiManualBufferBias)
        prefs.edit().putBoolean("wifiDynamicBufferEnabled", wifiDynamicBufferEnabled)
            .putInt("wifiManualBufferBiasPermille", (wifiManualBufferBias * 1000f).roundToInt())
            .apply()
    }
    LaunchedEffect(wifiClockCorrectionPpm) {
        engine.wifiClockCorrectionPpm = wifiClockCorrectionPpm
        NativeAudio.configureNetworkClockCorrectionLimitPpm(wifiClockCorrectionPpm)
        prefs.edit().putInt("wifiClockCorrectionPpm", wifiClockCorrectionPpm).apply()
    }
    LaunchedEffect(wifiLowLatencyEnabled) {
        engine.configureWifiLowLatency(wifiLowLatencyEnabled)
        prefs.edit().putBoolean("wifiLowLatencyEnabled", wifiLowLatencyEnabled).apply()
    }
    LaunchedEffect(wifiQosEnabled) {
        engine.configureWifiQos(wifiQosEnabled)
        prefs.edit().putBoolean("wifiQosEnabled", wifiQosEnabled).apply()
    }
    LaunchedEffect(wifiRetransmitEnabled) {
        engine.configureWifiRetransmit(wifiRetransmitEnabled)
        prefs.edit().putBoolean("wifiRetransmitEnabled", wifiRetransmitEnabled).apply()
    }
    LaunchedEffect(outputVolumePercent, output, running, usbOutputHostActive) {
        if (output == OutputSource.USB) {
            engine.outputVolumePercent = usbOutputVolumePercent
            if (usesUsbHostVolume)
                prefs.edit().putInt("usbOutputVolumePercent", usbOutputVolumePercent).apply()
            if (running) engine.setOutputVolumePercent(outputVolumePercent)
        } else {
            engine.outputVolumePercent = outputVolumePercent
        }
    }
    LaunchedEffect(wifiSendHost, wifiSendPort, wifiTransport, wifiCodec, wifiAacBitrate, wifiPacketDuration, wifiOpusFrameMs, wifiOpusProfile) {
        engine.configureWifiOpus(wifiOpusFrameMs, wifiOpusProfile)
        prefs.edit().putString("wifiSendHost", wifiSendHost).putString("wifiSendPort", wifiSendPort).putInt("wifiCodec", wifiCodec).putInt("wifiAacBitrate", wifiAacBitrate).putInt("wifiPacketDurationMs", wifiPacketDuration.toIntOrNull()?.coerceIn(1, 100) ?: 20).putInt("wifiOpusFrameMs", wifiOpusFrameMs).putInt("wifiOpusProfile", wifiOpusProfile).apply()
        if (wifiOutputEnabled && input != InputSource.WIFI) wifiActive = configureWifiForCurrentRoute()
    }
    LaunchedEffect(wifiReceiveHost, wifiReceivePort, wifiMinBuffer, wifiMaxBuffer, wifiMaxHold, wifiInputTimeout, wifiCodec, wifiAacBitrate, wifiTransport) {
        engine.wifiInputTimeoutMs = ((wifiInputTimeout.toFloatOrNull() ?: 1f) * 1000f).toInt().coerceIn(100, 60_000)
        prefs.edit().putString("wifiReceiveHost", wifiReceiveHost).putString("wifiReceivePort", wifiReceivePort).putString("wifiMinBuffer", wifiMinBuffer).putString("wifiMaxBuffer", wifiMaxBuffer).putInt("wifiMaxHoldMs", wifiMaxHold.toIntOrNull()?.coerceIn(0, 60_000) ?: 1000).putString("wifiInputTimeout", wifiInputTimeout).apply()
        if (input == InputSource.WIFI) wifiActive = configureWifiForCurrentRoute()
    }
    LaunchedEffect(toneWaveform, toneMusic, toneChannels, toneFrequency, toneFrequency2, toneDurationSeconds, toneClickIntervalMs, toneLevelDb, input) {
        prefs.edit().putInt("toneWaveform", toneWaveform).putInt("toneMusic", toneMusic).putInt("toneChannels", toneChannels).putFloat("toneFrequency", toneFrequency).putFloat("toneFrequency2", toneFrequency2).putFloat("toneDurationSeconds", toneDurationSeconds).putFloat("toneClickIntervalMs", toneClickIntervalMs).putInt("toneLevelDb", toneLevelDb).apply()
        engine.toneWaveform = toneWaveform
        engine.toneMusic = toneMusic
        engine.toneChannels = toneChannels
        engine.toneFrequency = toneFrequency
        engine.toneFrequency2 = toneFrequency2
        engine.toneDurationSeconds = toneDurationSeconds
        engine.toneClickIntervalMs = toneClickIntervalMs
        engine.toneLevel = Math.pow(10.0, toneLevelDb.toDouble() / 20.0).toFloat()
        engine.configureTone(input == InputSource.TEST_TONE)
        if (input == InputSource.TEST_TONE) engine.refreshNativeParameters()
    }
    LaunchedEffect(usbMaxBuffer) {
        val maxMs = usbMaxBuffer.toIntOrNull() ?: return@LaunchedEffect
        delay(500)
        val appliedMaxMs = maxMs.coerceIn(5, 200)
        prefs.edit().putInt("usbMaxBuffer", appliedMaxMs).apply()
        engine.configureUsbOutputBuffer(appliedMaxMs)
    }
    LaunchedEffect(usbInputBufferMaxMs) {
        val entered = usbInputBufferMaxMs.toIntOrNull() ?: return@LaunchedEffect
        delay(500)
        val applied = entered.coerceIn(5, 200)
        prefs.edit().putInt("usbInputBufferMaxMs", applied).apply()
        engine.configureUsbInputBuffer(applied)
    }
    LaunchedEffect(usbInputBurstPackets, usbOutputBurstPackets) {
        prefs.edit()
            .putInt("usbInputBurstPackets", usbInputBurstPackets)
            .putInt("usbOutputBurstPackets", usbOutputBurstPackets)
            .apply()
        engine.configureUsbBursts(usbInputBurstPackets, usbOutputBurstPackets)
    }
    LaunchedEffect(usbOutputDitherEnabled) {
        engine.configureUsbOutputDither(usbOutputDitherEnabled)
        prefs.edit().putBoolean("usbOutputDitherEnabled", usbOutputDitherEnabled).apply()
    }
    LaunchedEffect(systemOutputBufferMaxMs) {
        val entered = systemOutputBufferMaxMs.toIntOrNull() ?: return@LaunchedEffect
        delay(500)
        val applied = entered.coerceIn(5, 200)
        prefs.edit().putInt("systemOutputBufferMaxMs", applied).apply()
        engine.configureSystemOutputBuffer(applied)
    }
    LaunchedEffect(inputClockCorrectionEnabled) {
        prefs.edit().putBoolean("inputClockCorrectionEnabled", inputClockCorrectionEnabled).apply()
        engine.configureInputClockCorrection(inputClockCorrectionEnabled)
    }
    LaunchedEffect(builtInMicSource) {
        prefs.edit().putString("builtInMicSource", builtInMicSource.name).apply()
        engine.configureBuiltInMicSource(builtInMicSource)
    }
    LaunchedEffect(systemInputBufferMaxMs) {
        val entered = systemInputBufferMaxMs.toIntOrNull() ?: return@LaunchedEffect
        delay(500)
        val applied = entered.coerceIn(5, 200)
        prefs.edit().putInt("systemInputBufferMaxMs", applied).apply()
        engine.configureSystemInputBuffer(applied)
    }
    fun startMonitoring() {
        // A previous USB format fallback may have left a local notice visible;
        // the new start attempt will repopulate it only if the route fails.
        routeNotice = null
        syncEngine()
        ContextCompat.startForegroundService(
            context,
            Intent(context, AudioProcessingService::class.java).setAction(AudioProcessingService.ACTION_START)
        )
    }
    fun applyInputSelection(selected: InputSource) {
        input = selected
        channelPair = 0
        if (selected == InputSource.TEST_TONE && output == OutputSource.NONE) {
            output = OutputSource.SPEAKER
            routeNotice = "测试 Tone 需要本地输出，已切换到扬声器"
        }
        if (selected == InputSource.WIFI) wifiOutputEnabled = false
        wifiActive = configureWifiForCurrentRoute()
        syncEngine()
    }
    fun selectInput(selected: InputSource) {
        if (selected != InputSource.USB) {
            applyInputSelection(selected)
            return
        }
        val currentActivity = activity as? MainActivity
        if (currentActivity == null) {
            routeNotice = "无法打开 USB 声卡授权窗口"
            return
        }
        currentActivity.requestUsbAudioPermission(usbInputDeviceKey) { granted ->
            if (granted) applyInputSelection(selected)
            else routeNotice = if (currentActivity.hasUsbAudioDevice(usbInputDeviceKey))
                "USB 声卡授权被拒绝，未切换输入"
            else "未检测到 USB 声卡，未切换输入"
        }
    }
    fun applyOutputSelection(selected: OutputSource) {
        val applied = if (selected == OutputSource.NONE && input == InputSource.TEST_TONE) {
            routeNotice = "测试 Tone 需要本地输出，已保持扬声器输出"
            OutputSource.SPEAKER
        } else selected
        if (applied == OutputSource.BLUETOOTH && Build.VERSION.SDK_INT >= 31 &&
            ContextCompat.checkSelfPermission(context, Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED) {
            pendingBluetoothOutput = applied
            bluetoothPermissionLauncher.launch(Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            output = applied
            syncEngine()
        }
    }
    fun selectOutput(selected: OutputSource) {
        if (selected != OutputSource.USB) {
            applyOutputSelection(selected)
            return
        }
        val currentActivity = activity as? MainActivity
        if (currentActivity == null) {
            routeNotice = "无法打开 USB 声卡授权窗口"
            return
        }
        currentActivity.requestUsbAudioPermission(usbOutputDeviceKey) { granted ->
            if (granted) applyOutputSelection(selected)
            else routeNotice = if (currentActivity.hasUsbAudioDevice(usbOutputDeviceKey))
                "USB 声卡授权被拒绝，未切换输出"
            else "未检测到 USB 声卡，未切换输出"
        }
    }
    fun selectUsbDevice(key: String, forInput: Boolean) {
        val applySelection = {
            if (forInput) usbInputDeviceKey = key else usbOutputDeviceKey = key
            syncEngine()
        }
        val currentActivity = activity as? MainActivity
        if (currentActivity == null) applySelection()
        else currentActivity.requestUsbAudioPermission(key) { granted ->
            if (granted) applySelection()
            else routeNotice = "USB ${if (forInput) "输入" else "输出"}设备授权被拒绝，未切换设备"
        }
    }
    Scaffold(containerColor = Ink, topBar = {
        EngineControlBar(
            running = running,
            recording = recording,
            elapsed = elapsed,
            hasPermission = hasPermission,
            onStart = {
                if (!hasPermission) {
                    permissionLauncher.launch(Manifest.permission.RECORD_AUDIO)
                } else if (input == InputSource.USB || output == OutputSource.USB) {
                    val currentActivity = activity as? MainActivity
                    if (currentActivity == null) {
                        startMonitoring()
                    } else {
                        val usbKeys = listOfNotNull(
                            usbInputDeviceKey.takeIf { input == InputSource.USB },
                            usbOutputDeviceKey.takeIf { output == OutputSource.USB }
                        )
                        currentActivity.requestUsbAudioPermissions(usbKeys) { granted ->
                            if (granted) startMonitoring()
                            else routeNotice = "USB 输入或输出设备授权被拒绝，未启动监听"
                        }
                    }
                } else {
                    startMonitoring()
                }
            },
            onStop = {
                context.startService(Intent(context, AudioProcessingService::class.java).setAction(AudioProcessingService.ACTION_STOP))
            },
            onRecordingChange = {
                if (running) {
                    engine.setRecording(!recording, dryRecordingBitDepth, wetRecordingBitDepth)
                    recording = engine.isRecording
                    if (!recording) elapsed = 0
                }
            }
        )
    }) { pad ->
        Column(
            Modifier.fillMaxSize().padding(pad).padding(horizontal = 16.dp)
                .verticalScroll(when (currentPage) { 0 -> consoleScrollState; 1 -> processingScrollState; else -> logScrollState }),
            verticalArrangement = Arrangement.spacedBy(14.dp)
        ) {
            Spacer(Modifier.height(2.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.Bottom) { Column { Text("LOW-LATENCY DSP CONSOLE", color = Muted, fontSize = 11.sp, letterSpacing = 1.2.sp) }; Text(if (running) "RUNNING" else "STANDBY", color = if (running) Teal else Muted, fontSize = 12.sp, fontWeight = FontWeight.Bold) }
            TabRow(
                selectedTabIndex = currentPage,
                containerColor = Panel,
                contentColor = Teal,
                modifier = Modifier.fillMaxWidth()
            ) {
                Tab(
                    selected = currentPage == 0,
                    onClick = {
                        currentPage = 0
                        prefs.edit().putInt("mainPage", 0).apply()
                    },
                    text = { Text("控制台") }
                )
                Tab(
                    selected = currentPage == 1,
                    onClick = {
                        currentPage = 1
                        prefs.edit().putInt("mainPage", 1).apply()
                    },
                    text = { Text("处理链") }
                )
                Tab(
                    selected = currentPage == 2,
                    onClick = {
                        currentPage = 2
                        prefs.edit().putInt("mainPage", 2).apply()
                    },
                    text = { Text("日志") }
                )
                Tab(
                    selected = currentPage == 3,
                    onClick = { currentPage = 3; prefs.edit().putInt("mainPage", 3).apply() },
                    text = { Text("信息") }
                )
            }
            if (currentPage == 0) {
            ScreenAlwaysOnOption(screenAlwaysOn) { enabled ->
                screenAlwaysOn = enabled
                prefs.edit().putBoolean("screenAlwaysOn", enabled).apply()
            }
            VolumeControlPanel(outputVolumePercent, usesUsbHostVolume, output != OutputSource.NONE && (output != OutputSource.USB || running)) { value ->
                if (usesUsbHostVolume) {
                    usbOutputVolumePercent = value
                } else {
                    engine.setOutputVolumePercent(value)
                    val actualSystemVolumePercent = engine.systemVolumePercent()
                    systemOutputVolumePercent = actualSystemVolumePercent
                    if (output != OutputSource.USB)
                        engine.outputVolumePercent = actualSystemVolumePercent
                }
            }
            LevelPanel(inputLevelL, inputLevelR, outputLevelL, outputLevelR, inputPeakL, inputPeakR, outputPeakL, outputPeakR, limiterGain, limiterReleaseMs, loudnessBaseGain, loudnessPeakGain, peakNormalizationBaseGain, peakNormalizationProtectionGain, running, running && effects.dspEnabled && effects.limiterEnabled, running && effects.dspEnabled && effects.loudnessEnabled, running && effects.dspEnabled && effects.peakNormalizationEnabled, running && input == InputSource.WIFI && wifiActive, wifiReceiveStats, running && input != InputSource.WIFI && wifiOutputEnabled && wifiActive, wifiTransmitStats, waveformData, showWaveforms, showLevelMeters, { showWaveforms = it; prefs.edit().putBoolean("showWaveforms", it).apply() }, { showLevelMeters = it; prefs.edit().putBoolean("showLevelMeters", it).apply() }, { NativeAudio.clearNetworkReceiveStats(); wifiReceiveStats = NativeAudio.networkReceiveStats() })
            RoutingPanel2(
                input, { selectInput(it) }, output, { selectOutput(it) },
                systemInputDevices, systemInputDeviceKey, { systemInputDeviceKey = it; syncEngine() },
                systemOutputDevices, systemOutputDeviceKey, { systemOutputDeviceKey = it; syncEngine() },
                usbHostDevices, usbInputDeviceKey, { selectUsbDevice(it, true) },
                usbOutputDeviceKey, { selectUsbDevice(it, false) },
                wifiOutputEnabled, { enabled -> if (input != InputSource.WIFI) { wifiOutputEnabled = enabled; wifiActive = configureWifiForCurrentRoute(); syncEngine() } },
                channelPairs, channelPair, { channelPair = it; syncEngine() }, routeNotice
            )
            if (input == InputSource.TEST_TONE) TonePanel(toneWaveform, toneMusic, toneChannels, toneFrequency, toneFrequency2, toneDurationSeconds, toneClickIntervalMs, toneLevelDb, { selected -> toneWaveform = selected; when (selected) { 4 -> { toneFrequency = 20f; toneFrequency2 = 20_000f }; 6 -> { toneFrequency = 19_000f; toneFrequency2 = 20_000f }; else -> Unit } }, { toneMusic = it }, { toneChannels = it }, { toneFrequency = it }, { toneFrequency2 = it }, { toneDurationSeconds = it }, { toneClickIntervalMs = it }, { toneLevelDb = it }) {
                WavFilePanel(
                    state = wavPlayback,
                    running = running,
                    loading = wavLoading,
                    error = wavError,
                    onChoose = { wavPicker.launch(arrayOf("audio/*", "application/octet-stream")) },
                    onPlay = { engine.playWav(it); wavPlayback = engine.wavPlaybackState() },
                    onStop = { engine.stopWav(); wavPlayback = engine.wavPlaybackState() },
                    onRelease = {
                        wavScope.launch {
                            wavLoading = true
                            wavError = null
                            try {
                                engine.releaseWav()
                                wavPlayback = engine.wavPlaybackState()
                            } catch (cancelled: CancellationException) {
                                throw cancelled
                            } catch (error: Exception) {
                                wavError = error.message ?: "释放 WAV 文件失败"
                            } finally {
                                wavLoading = false
                            }
                        }
                    },
                    onSeek = { engine.seekWav(it); wavPlayback = engine.wavPlaybackState() }
                )
            }
            EnginePanelWithIoRates(rate, { rate = it; syncEngine() }, outputRate, { outputRate = it; syncEngine() }, buffer, { buffer = it; syncEngine() }, running)
            RecordingPanel(
                dryBits = dryRecordingBitDepth,
                wetBits = wetRecordingBitDepth,
                recording = recording,
                onDryBitDepthChange = { bits ->
                    dryRecordingBitDepth = bits
                    prefs.edit().putInt("dryRecordingBitDepth", bits).apply()
                },
                onWetBitDepthChange = { bits ->
                    wetRecordingBitDepth = bits
                    prefs.edit().putInt("wetRecordingBitDepth", bits).apply()
                }
            )
            if (input == InputSource.BUILT_IN || input == InputSource.USB) {
                InputClockPanel(
                    info = inputClockInfo,
                    enabled = inputClockCorrectionEnabled,
                    onEnabledChange = { inputClockCorrectionEnabled = it },
                    running = running,
                    hasOutput = output != OutputSource.NONE && output != OutputSource.WIFI
                )
            }
            SystemInputPanel(
                info = inputInfo,
                visible = input != InputSource.USB && input != InputSource.WIFI,
                maxBufferMs = systemInputBufferMaxMs,
                onMaxBufferMsChange = { systemInputBufferMaxMs = it },
                showMicSource = input == InputSource.BUILT_IN,
                micSource = builtInMicSource,
                onMicSourceChange = { builtInMicSource = it }
            )
            SystemOutputPanel(outputInfo, output != OutputSource.USB && output != OutputSource.NONE, systemOutputBufferMaxMs) { systemOutputBufferMaxMs = it }
            if (input == InputSource.USB || output == OutputSource.USB) {
                UsbAudioPanel(usbMaxBuffer, usbInputBufferMaxMs, usbInputBitDepth, usbOutputBitDepth, usbOutputDitherEnabled, usbInputBurstPackets, usbOutputBurstPackets, input == InputSource.USB, output == OutputSource.USB, running, usbStats, { usbMaxBuffer = it }, { usbInputBufferMaxMs = it }, { usbInputBitDepth = it }, { usbOutputBitDepth = it }, { usbOutputDitherEnabled = it }, { usbInputBurstPackets = it }, { usbOutputBurstPackets = it })
            }
            Float32Badge()
            WifiAudioPanel(rate, wifiSendHost, wifiSendPort, wifiTransport, wifiCodec, wifiAacBitrate, wifiPacketDuration, wifiOpusFrameMs, wifiOpusProfile, wifiOutputEnabled && wifiActive, { wifiSendHost = it }, { wifiSendPort = it }, { wifiTransport = it; prefs.edit().putInt("wifiTransport", it).apply() }, { wifiCodec = it }, { wifiAacBitrate = it }, { wifiPacketDuration = it }, { wifiOpusFrameMs = it }, { wifiOpusProfile = it }, wifiReceiveHost, wifiReceivePort, wifiMinBuffer, wifiMaxBuffer, wifiMaxHold, wifiInputTimeout, input == InputSource.WIFI && wifiActive, { wifiReceiveHost = it }, { wifiReceivePort = it }, { wifiMinBuffer = it }, { wifiMaxBuffer = it }, { wifiMaxHold = it }, { wifiInputTimeout = it }, wifiClockCorrectionEnabled, { enabled -> wifiClockCorrectionEnabled = enabled }, wifiLowLatencyEnabled, { enabled -> wifiLowLatencyEnabled = enabled }, wifiDynamicBufferEnabled, { enabled -> wifiDynamicBufferEnabled = enabled }, wifiManualBufferBias, { bias -> wifiManualBufferBias = bias }, clockCorrectionPpm = wifiClockCorrectionPpm, onClockCorrectionPpm = { ppm -> wifiClockCorrectionPpm = ppm }, networkQosEnabled = wifiQosEnabled, onNetworkQosEnabled = { enabled -> wifiQosEnabled = enabled }, retransmitEnabled = wifiRetransmitEnabled, onRetransmitEnabled = { enabled -> wifiRetransmitEnabled = enabled })
            Spacer(Modifier.height(12.dp))
            } else if (currentPage == 1) {
                SectionTitle("处理链", "DSP CHAIN")
                Text("在此页面启用或调整 EQ、谐波激励、混响、动态处理、响度标准化、峰值标准化与限制器。修改会实时同步到音频引擎。", color = Muted, fontSize = 12.sp)
                ProcessingControlPanel(effects) { effects = it }
                EqBandsPanel(effects, rate) { effects = it }
                HarmonicExciterPanel(effects, rate) { effects = it }
                UnifiedEffectsPanel(effects) { effects = it }
                Spacer(Modifier.height(12.dp))
            } else if (currentPage == 2) {
                LogPanel(nativeLogs, { NativeAudio.clearLogs(); nativeLogs = emptyList() })
            } else {
                DeviceInfoPanel(deviceInfo)
            }
        }
    }
}

@Composable
private fun LogPanel(lines: List<String>, onClear: () -> Unit) {
    Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                Column {
                    Text("运行日志", color = Color.White, fontWeight = FontWeight.Bold)
                    Text("最近 ${lines.size.coerceAtMost(1000)} 条 · 最新在上", color = Muted, fontSize = 11.sp)
                }
                TextButton(onClick = onClear) { Text("清空", color = Teal) }
            }
            if (lines.isEmpty()) {
                Text("暂无日志", color = Muted, fontSize = 12.sp)
            } else {
                Text(
                    lines.asReversed().joinToString("\n"),
                    color = Color(0xFFD8E2E5),
                    fontSize = 10.sp,
                    lineHeight = 14.sp,
                    fontFamily = androidx.compose.ui.text.font.FontFamily.Monospace,
                    modifier = Modifier.fillMaxWidth()
                )
            }
        }
    }
}

@Composable private fun VolumeControlPanel(value: Int, usb: Boolean, enabled: Boolean, onChange: (Int) -> Unit) {
    Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) { Text("输出音量", color = Color.White, fontWeight = FontWeight.SemiBold); Text("$value% · ${if (usb) "USB Host" else "AAudio 系统"}", color = Teal, fontSize = 12.sp) }
            Slider(value = value.toFloat(), onValueChange = { onChange(it.roundToInt().coerceIn(0, 100)) }, valueRange = 0f..100f, steps = 99, enabled = enabled)
        }
    }
}
@Composable private fun ScreenAlwaysOnOption(enabled: Boolean, onEnabledChange: (Boolean) -> Unit) {
    Card(
        colors = CardDefaults.cardColors(containerColor = Panel),
        shape = RoundedCornerShape(12.dp),
        modifier = Modifier.fillMaxWidth()
    ) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 11.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            Column(modifier = Modifier.weight(1f)) {
                Text("屏幕常亮", color = Color.White, fontWeight = FontWeight.SemiBold, fontSize = 13.sp)
                Text("保持屏幕唤醒，避免监视过程中自动息屏", color = Muted, fontSize = 11.sp)
            }
            Switch(checked = enabled, onCheckedChange = onEnabledChange)
        }
    }
}
@Composable private fun LevelPanel(inputL: Float, inputR: Float, outputL: Float, outputR: Float, limiterGain: Float, limiterReleaseMs: Float, active: Boolean, limiterActive: Boolean) { Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth()) { Column(Modifier.padding(16.dp)) { Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) { Text("信号电平", color = Color.White, fontWeight = FontWeight.SemiBold); Text("峰值监视 · ${if (active) "实时" else "待机"}", color = Muted, fontSize = 12.sp) }; Spacer(Modifier.height(13.dp)); MeterRow("INPUT L / DRY", inputL, Teal); Spacer(Modifier.height(6.dp)); MeterRow("INPUT R / DRY", inputR, Teal); Spacer(Modifier.height(8.dp)); MeterRow("OUTPUT L / WET", outputL, Amber); Spacer(Modifier.height(6.dp)); MeterRow("OUTPUT R / WET", outputR, Amber); Spacer(Modifier.height(12.dp)); HorizontalDivider(color = Color(0xFF344248)); Spacer(Modifier.height(9.dp)); Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) { Text("LIMITER", color = Color.White, fontSize = 11.sp, fontWeight = FontWeight.Bold); Text(if (limiterActive) "ACTIVE" else "BYPASS", color = if (limiterActive) Teal else Muted, fontSize = 10.sp, fontWeight = FontWeight.Bold) }; Spacer(Modifier.height(5.dp)); Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) { Text("GAIN", color = Muted, fontSize = 10.sp); Text("%.6f".format(limiterGain), color = Color.White, fontSize = 11.sp); Text("RELEASE", color = Muted, fontSize = 10.sp); Text(limiterReleaseStatus(limiterReleaseMs), color = Color.White, fontSize = 11.sp) } } } }
@Composable private fun MeterRow(label: String, level: Float, tint: Color) { Row(verticalAlignment = Alignment.CenterVertically) { Text(label, color = Muted, fontSize = 10.sp, modifier = Modifier.width(86.dp)); LinearProgressIndicator(progress = { level.coerceIn(0f, 1f) }, modifier = Modifier.weight(1f).height(7.dp).clip(RoundedCornerShape(4.dp)), color = tint, trackColor = Color(0xFF2C3B40)); Text("${(-60 + level * 60).toInt()} dB", color = Color.White, fontSize = 11.sp, modifier = Modifier.width(52.dp).padding(start = 8.dp)) } }
@Composable private fun TonePanel(waveform: Int, music: Int, channels: Int, frequency: Float, frequency2: Float, durationSeconds: Float, clickIntervalMs: Float, levelDb: Int, onWaveform: (Int) -> Unit, onMusic: (Int) -> Unit, onChannels: (Int) -> Unit, onFrequency: (Float) -> Unit, onFrequency2: (Float) -> Unit, onDurationSeconds: (Float) -> Unit, onClickIntervalMs: (Float) -> Unit, onLevelDb: (Int) -> Unit, wavContent: @Composable () -> Unit) {
    Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            SectionTitle("测试 Tone / 音乐", "SIGNAL GENERATOR")
            Text("信号类型", color = Muted, fontSize = 12.sp)
            ToneChoiceRow(listOf("正弦波", "方波", "三角波", "噪声", "对数扫频", "脉冲", "双音 IMD", "测试音乐", "WAV 文件"), waveform, onWaveform)
            Text("声道", color = Muted, fontSize = 12.sp)
            ToneChoiceRow(listOf("双声道", "仅左声道", "仅右声道"), channels, onChannels)
            when (waveform) {
                4 -> {
                    EffectSlider("起始频率", "1 Hz - 20 kHz", frequency, 1f..20000f, onFrequency, "${frequency.toInt()} Hz")
                    EffectSlider("结束频率", "1 Hz - 20 kHz", frequency2, 1f..20000f, onFrequency2, "${frequency2.toInt()} Hz")
                    EffectSlider("扫频时长", "循环对数扫频", durationSeconds, 1f..60f, onDurationSeconds, "${"%.1f".format(durationSeconds)} s")
                }
                5 -> EffectSlider("脉冲间隔", "单样本脉冲", clickIntervalMs, 50f..5000f, onClickIntervalMs, "${clickIntervalMs.toInt()} ms")
                6 -> {
                    Text("常用 IMD 预设", color = Muted, fontSize = 12.sp)
                    ImdPresetRow(frequency, frequency2) { first, second ->
                        onFrequency(first)
                        onFrequency2(second)
                    }
                    EffectSlider("频率 1", "双音等幅混合", frequency, 1f..20000f, onFrequency, "${frequency.toInt()} Hz")
                    EffectSlider("频率 2", "双音等幅混合", frequency2, 1f..20000f, onFrequency2, "${frequency2.toInt()} Hz")
                }
                7 -> {
                    Text("曲目", color = Muted, fontSize = 12.sp)
                    ToneMusicDropdown(music, onMusic)
                    Text("公版旋律片段 · 实时合成 · 循环播放", color = Teal, fontSize = 11.sp)
                }
                8 -> wavContent()
                3 -> Unit
                else -> {
                    EffectSlider("频率", "1 Hz - 20 kHz", frequency, 1f..20000f, onFrequency, "${frequency.toInt()} Hz")
                    Text("常用频率", color = Muted, fontSize = 12.sp)
                    FrequencyChoiceRow(frequency, onFrequency)
                }
            }
            Text("音量", color = Muted, fontSize = 12.sp)
            ToneLevelChoiceRow(levelDb, onLevelDb)
        }
    }
}
@Composable private fun ToneMusicDropdown(selected: Int, onSelect: (Int) -> Unit) {
    var expanded by remember { mutableStateOf(false) }
    Box(Modifier.fillMaxWidth()) {
        OutlinedButton(onClick = { expanded = true }, modifier = Modifier.fillMaxWidth()) {
            Text(ToneMusicNames.getOrElse(selected) { ToneMusicNames.first() }, color = Color.White, modifier = Modifier.weight(1f))
            Icon(Icons.Outlined.ArrowDropDown, contentDescription = "选择测试音乐", tint = Teal)
        }
        DropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
            ToneMusicNames.forEachIndexed { index, name ->
                DropdownMenuItem(
                    text = { Text(name) },
                    onClick = { onSelect(index); expanded = false },
                    leadingIcon = { if (selected == index) Icon(Icons.Outlined.Check, contentDescription = null, tint = Teal) }
                )
            }
        }
    }
}
@Composable private fun ToneChoiceRow(items: List<String>, selected: Int, onSelect: (Int) -> Unit) { Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) { items.forEachIndexed { index, label -> FilterChip(selected = selected == index, onClick = { onSelect(index) }, label = { Text(label, fontSize = 12.sp) }) } } }
@Composable private fun FrequencyChoiceRow(frequency: Float, onFrequency: (Float) -> Unit) {
    val commonFrequencies = listOf(100f to "100 Hz", 440f to "440 Hz", 1000f to "1 kHz", 2000f to "2 kHz", 5000f to "5 kHz", 10000f to "10 kHz")
    Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        commonFrequencies.forEach { (value, label) ->
            FilterChip(
                selected = kotlin.math.abs(frequency - value) < 0.5f,
                onClick = { onFrequency(value) },
                label = { Text(label, fontSize = 12.sp) }
            )
        }
    }
}
@Composable private fun ImdPresetRow(frequency: Float, frequency2: Float, onPreset: (Float, Float) -> Unit) {
    val presets = listOf(
        Triple(19_000f, 20_000f, "CCIF 19+20 kHz"),
        Triple(60f, 7_000f, "60 Hz + 7 kHz"),
        Triple(250f, 8_000f, "250 Hz + 8 kHz"),
        Triple(1_000f, 1_100f, "1 kHz + 1.1 kHz")
    )
    Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        presets.forEach { (first, second, label) ->
            FilterChip(
                selected = kotlin.math.abs(frequency - first) < 0.5f && kotlin.math.abs(frequency2 - second) < 0.5f,
                onClick = { onPreset(first, second) },
                label = { Text(label, fontSize = 12.sp) }
            )
        }
    }
}
@Composable private fun ToneLevelChoiceRow(levelDb: Int, onLevelDb: (Int) -> Unit) {
    val levels = listOf(-24, -18, -12, -6, 0)
    Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        levels.forEach { value ->
            FilterChip(
                selected = levelDb == value,
                onClick = { onLevelDb(value) },
                label = { Text("${value} dB", fontSize = 12.sp) }
            )
        }
    }
}
@Composable private fun LevelPanel(inputL: Float, inputR: Float, outputL: Float, outputR: Float, inputPeakL: Float, inputPeakR: Float, outputPeakL: Float, outputPeakR: Float, limiterGain: Float, limiterReleaseMs: Float, active: Boolean, limiterActive: Boolean) { Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth()) { Column(Modifier.padding(16.dp)) { Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) { Text("信号电平", color = Color.White, fontWeight = FontWeight.SemiBold); Text("峰值监视 · ${if (active) "实时" else "待机"}", color = Muted, fontSize = 12.sp) }; Spacer(Modifier.height(13.dp)); MeterRowPeak("INPUT L / DRY", inputL, inputPeakL, Teal); Spacer(Modifier.height(6.dp)); MeterRowPeak("INPUT R / DRY", inputR, inputPeakR, Teal); Spacer(Modifier.height(8.dp)); MeterRowPeak("OUTPUT L / WET", outputL, outputPeakL, Amber); Spacer(Modifier.height(6.dp)); MeterRowPeak("OUTPUT R / WET", outputR, outputPeakR, Amber); Spacer(Modifier.height(12.dp)); HorizontalDivider(color = Color(0xFF344248)); Spacer(Modifier.height(9.dp)); Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) { Text("LIMITER", color = Color.White, fontSize = 11.sp, fontWeight = FontWeight.Bold); Text(if (limiterActive) "ACTIVE" else "BYPASS", color = if (limiterActive) Teal else Muted, fontSize = 10.sp, fontWeight = FontWeight.Bold) }; Spacer(Modifier.height(5.dp)); Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) { Text("GAIN", color = Muted, fontSize = 10.sp); Text("%.6f".format(limiterGain), color = Color.White, fontSize = 11.sp); Text("RELEASE", color = Muted, fontSize = 10.sp); Text(limiterReleaseStatus(limiterReleaseMs), color = Color.White, fontSize = 11.sp) } } } }
@Composable private fun MeterRowPeak(label: String, level: Float, peak: Float, tint: Color) { Row(verticalAlignment = Alignment.CenterVertically) { Text(label, color = Muted, fontSize = 10.sp, modifier = Modifier.width(86.dp)); Box(Modifier.weight(1f).height(12.dp)) { LinearProgressIndicator(progress = { level.coerceIn(0f, 1f) }, modifier = Modifier.fillMaxWidth().height(7.dp).align(Alignment.Center).clip(RoundedCornerShape(4.dp)), color = tint, trackColor = Color(0xFF2C3B40)); Canvas(Modifier.fillMaxWidth().height(12.dp)) { val x = size.width * peak.coerceIn(0f, 1f); drawCircle(Color.White, 4.dp.toPx(), androidx.compose.ui.geometry.Offset(x, size.height / 2f)) } }; Column(Modifier.width(76.dp).padding(start = 8.dp)) { Text(dbText(level), color = Color.White, fontSize = 11.sp); Text("P ${dbText(peak)}", color = Amber, fontSize = 9.sp) } } }
@Composable private fun MeterNumberRow(label: String, level: Float, peak: Float) {
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
        Text(label, color = Muted, fontSize = 10.sp)
        Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            Text(dbText(level), color = Color.White, fontSize = 11.sp)
            Text("P ${dbText(peak)}", color = Amber, fontSize = 9.sp)
        }
    }
}

@Composable private fun LevelPanel(
    inputL: Float, inputR: Float, outputL: Float, outputR: Float,
    inputPeakL: Float, inputPeakR: Float, outputPeakL: Float, outputPeakR: Float,
    limiterGain: Float, limiterReleaseMs: Float, loudnessBaseGain: Float, loudnessPeakGain: Float,
    peakNormalizationBaseGain: Float, peakNormalizationProtectionGain: Float,
    active: Boolean, limiterActive: Boolean, loudnessActive: Boolean, peakNormalizationActive: Boolean,
    wifiReceiveActive: Boolean, wifiStats: LongArray,
    wifiTransmitActive: Boolean, wifiTransmitStats: LongArray,
    waveformData: FloatArray, showWaveforms: Boolean, showLevelMeters: Boolean,
    onShowWaveforms: (Boolean) -> Unit, onShowLevelMeters: (Boolean) -> Unit,
    onClearWifiStats: () -> Unit
) {
    Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                Text("信号电平", color = Color.White, fontWeight = FontWeight.SemiBold)
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("电平条", color = Muted, fontSize = 11.sp)
                    Switch(checked = showLevelMeters, onCheckedChange = onShowLevelMeters)
                    Spacer(Modifier.width(8.dp))
                    Text("波形", color = Muted, fontSize = 11.sp)
                    Switch(checked = showWaveforms, onCheckedChange = onShowWaveforms)
                }
            }
            Spacer(Modifier.height(13.dp))
            if (showLevelMeters) {
                MeterRowPeak("INPUT L / DRY", inputL, inputPeakL, Teal)
                Spacer(Modifier.height(6.dp)); MeterRowPeak("INPUT R / DRY", inputR, inputPeakR, Teal)
                Spacer(Modifier.height(8.dp)); MeterRowPeak("OUTPUT L / WET", outputL, outputPeakL, Amber)
                Spacer(Modifier.height(6.dp)); MeterRowPeak("OUTPUT R / WET", outputR, outputPeakR, Amber)
            } else {
                MeterNumberRow("INPUT L / DRY", inputL, inputPeakL)
                Spacer(Modifier.height(6.dp)); MeterNumberRow("INPUT R / DRY", inputR, inputPeakR)
                Spacer(Modifier.height(8.dp)); MeterNumberRow("OUTPUT L / WET", outputL, outputPeakL)
                Spacer(Modifier.height(6.dp)); MeterNumberRow("OUTPUT R / WET", outputR, outputPeakR)
            }
            if (showWaveforms) {
                Spacer(Modifier.height(10.dp)); WaveformView("DRY", waveformData, 0, Teal)
                Spacer(Modifier.height(6.dp)); WaveformView("INPUT L-R", waveformData, 1024, Color(0xFF89B4FA))
                Spacer(Modifier.height(6.dp)); WaveformView("WET", waveformData, 512, Amber)
                Spacer(Modifier.height(6.dp)); WaveformView("OUTPUT L-R", waveformData, 1536, Color(0xFFFFB86B))
                Text("L-R 平线表示对应左右声道相同或静音", color = Muted, fontSize = 10.sp)
            }
            Spacer(Modifier.height(12.dp)); HorizontalDivider(color = Color(0xFF344248)); Spacer(Modifier.height(9.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("LIMITER", color = Color.White, fontSize = 11.sp, fontWeight = FontWeight.Bold)
                Text(if (limiterActive) "ACTIVE" else "BYPASS", color = if (limiterActive) Teal else Muted, fontSize = 10.sp, fontWeight = FontWeight.Bold)
            }
            Spacer(Modifier.height(5.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("GAIN", color = Muted, fontSize = 10.sp); Text("%.6f".format(limiterGain), color = Color.White, fontSize = 11.sp)
                Text("RELEASE", color = Muted, fontSize = 10.sp); Text(limiterReleaseStatus(limiterReleaseMs), color = Color.White, fontSize = 11.sp)
            }
            Spacer(Modifier.height(10.dp)); HorizontalDivider(color = Color(0xFF344248)); Spacer(Modifier.height(9.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("LOUDNORM", color = Color.White, fontSize = 11.sp, fontWeight = FontWeight.Bold)
                Text(if (loudnessActive) "ACTIVE" else "BYPASS", color = if (loudnessActive) Teal else Muted, fontSize = 10.sp, fontWeight = FontWeight.Bold)
            }
            Spacer(Modifier.height(5.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("响度增益", color = Muted, fontSize = 10.sp)
                Text("%.6f ×".format(loudnessBaseGain), color = Color.White, fontSize = 11.sp)
            }
            Spacer(Modifier.height(4.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("峰值保护增益", color = Muted, fontSize = 10.sp)
                Text("%.6f ×".format(loudnessPeakGain), color = Color.White, fontSize = 11.sp)
            }
            Spacer(Modifier.height(10.dp)); HorizontalDivider(color = Color(0xFF344248)); Spacer(Modifier.height(9.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("PEAKNORM", color = Color.White, fontSize = 11.sp, fontWeight = FontWeight.Bold)
                Text(if (peakNormalizationActive) "ACTIVE" else "BYPASS", color = if (peakNormalizationActive) Teal else Muted, fontSize = 10.sp, fontWeight = FontWeight.Bold)
            }
            Spacer(Modifier.height(5.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("标准化增益", color = Muted, fontSize = 10.sp)
                Text("%.6f ×".format(if (peakNormalizationActive) peakNormalizationBaseGain else 1f), color = Color.White, fontSize = 11.sp)
            }
            Spacer(Modifier.height(4.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text("峰值保护增益", color = Muted, fontSize = 10.sp)
                Text("%.6f ×".format(if (peakNormalizationActive) peakNormalizationProtectionGain else 1f), color = Color.White, fontSize = 11.sp)
            }
            if (wifiReceiveActive) {
                Spacer(Modifier.height(10.dp)); HorizontalDivider(color = Color(0xFF344248)); Spacer(Modifier.height(9.dp))
                WifiReceiveMonitor(wifiStats, onClearWifiStats)
            }
            if (wifiTransmitActive) {
                Spacer(Modifier.height(10.dp)); HorizontalDivider(color = Color(0xFF344248)); Spacer(Modifier.height(9.dp))
                WifiTransmitMonitor(wifiTransmitStats)
            }
        }
    }
}

@Composable private fun WifiReceiveMonitor(stats: LongArray, onClearStats: () -> Unit) {
    val currentMs = stats.getOrElse(0) { 0L }
    val minEvents = stats.getOrElse(1) { 0L }
    val maxEvents = stats.getOrElse(2) { 0L }
    val minMs = stats.getOrElse(3) { 0L }
    val maxMs = stats.getOrElse(4) { 0L }
    val targetMs = stats.getOrElse(5) { 0L }
    val jitterTenthsMs = stats.getOrElse(6) { 0L }
    val maxJitterTenthsMs = stats.getOrElse(7) { 0L }
    val correctionPpm = stats.getOrElse(8) { 0L }
    val retransmitRequests = stats.getOrElse(9) { 0L }
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text("WI-FI AUDIO RX", color = Color.White, fontSize = 11.sp, fontWeight = FontWeight.Bold, modifier = Modifier.weight(1f))
        Text("RECEIVING", color = Teal, fontSize = 10.sp, fontWeight = FontWeight.Bold)
        IconButton(onClick = onClearStats, modifier = Modifier.size(30.dp)) {
            Icon(Icons.Outlined.DeleteSweep, contentDescription = "清空 MIN/MAX 统计", tint = Muted)
        }
    }
    Spacer(Modifier.height(5.dp))
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text("BUFFER", color = Muted, fontSize = 10.sp)
        Text("$currentMs ms", color = Color.White, fontSize = 11.sp)
        Text("MIN $minMs ms", color = Muted, fontSize = 10.sp)
        Text("$minEvents 次", color = Color.White, fontSize = 11.sp)
        Text("MAX $maxMs ms", color = Muted, fontSize = 10.sp)
        Text("$maxEvents 次", color = Color.White, fontSize = 11.sp)
    }
    Spacer(Modifier.height(4.dp))
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text("TARGET $targetMs ms", color = Muted, fontSize = 10.sp)
        Text("JITTER %.1f ms".format(jitterTenthsMs / 10f), color = Color.White, fontSize = 11.sp)
        Text("MAX JITTER %.1f ms".format(maxJitterTenthsMs / 10f), color = Color.White, fontSize = 11.sp)
    }
    Spacer(Modifier.height(4.dp))
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text("CLOCK CORRECTION ${if (correctionPpm >= 0) "+" else ""}${correctionPpm} ppm", color = Color.White, fontSize = 11.sp)
    }
    Spacer(Modifier.height(4.dp))
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text("RETRANSMIT REQUESTS $retransmitRequests", color = Color.White, fontSize = 11.sp)
    }
}
@Composable private fun WifiTransmitMonitor(stats: LongArray) {
    val transport = if (stats.getOrElse(0) { 0L }.toInt() == 1) "TCP" else "UDP"
    val codec = when (stats.getOrElse(1) { 0L }.toInt()) { 1 -> "AAC-LC"; 2 -> "Opus"; else -> "PCM Float32" }
    val bitrate = stats.getOrElse(2) { 0L }
    val bytesPerSecond = stats.getOrElse(3) { 0L }
    val packetsPerSecond = stats.getOrElse(4) { 0L }
    val jitterTenthsMs = stats.getOrElse(5) { 0L }
    val retransmittedPackets = stats.getOrElse(6) { 0L }
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text("WI-FI AUDIO TX", color = Color.White, fontSize = 11.sp, fontWeight = FontWeight.Bold, modifier = Modifier.weight(1f))
        Text("TRANSMITTING", color = Teal, fontSize = 10.sp, fontWeight = FontWeight.Bold)
    }
    Spacer(Modifier.height(5.dp))
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text("$transport · $codec", color = Muted, fontSize = 10.sp)
        Text(if (bitrate >= 1000) "${bitrate / 1000} kbps" else "$bitrate bps", color = Color.White, fontSize = 11.sp)
    }
    Spacer(Modifier.height(4.dp))
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text("SPEED ${bytesPerSecond / 1024} KB/s", color = Muted, fontSize = 10.sp)
        Text("${packetsPerSecond} pkt/s", color = Color.White, fontSize = 11.sp)
        Text("JITTER %.1f ms".format(jitterTenthsMs / 10f), color = Color.White, fontSize = 11.sp)
    }
    Spacer(Modifier.height(4.dp))
    Text("RETRANSMITTED $retransmittedPackets", color = Color.White, fontSize = 11.sp)
}

@Composable private fun DeviceInfoPanel(info: DeviceInfoSnapshot) {
    Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(8.dp), modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            SectionTitle("信息", "DEVICE INFO")
            InfoRow("内存占用", "${info.processMemoryMb} MB / ${info.totalMemoryMb} MB")
            InfoRow("当前耗电", info.currentMa?.let { "${it} mA" } ?: "不可用")
            InfoRow("当前功率", info.powerMw?.let { "${it} mW" } ?: "不可用")
            InfoRow("温度", info.temperatureC?.let { "%.1f °C".format(it) } ?: "不可用")
            InfoRow("本机 IP", info.ips.ifEmpty { listOf("不可用") }.joinToString("  "))
            InfoRow("Wi-Fi 信号", info.wifiRssiDbm?.let { "${it} dBm" + (info.wifiSignalPercent?.let { p -> "  ·  $p%" } ?: "") } ?: "未连接")
            InfoRow("Wi-Fi 链路速率", when {
                info.wifiTxLinkSpeedMbps != null && info.wifiRxLinkSpeedMbps != null -> "↓${info.wifiRxLinkSpeedMbps} / ↑${info.wifiTxLinkSpeedMbps} Mbps"
                info.wifiTxLinkSpeedMbps != null -> "↑${info.wifiTxLinkSpeedMbps} Mbps"
                info.wifiRxLinkSpeedMbps != null -> "↓${info.wifiRxLinkSpeedMbps} Mbps"
                else -> "不可用"
            })
            InfoRow("Wi-Fi 频段", info.wifiBand ?: "不可用")
            if (info.wifiStandard != null) InfoRow("Wi-Fi 协议", info.wifiStandard)
        }
    }
}

@Composable private fun InfoRow(label: String, value: String) {
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
        Text(label, color = Muted, fontSize = 12.sp)
        Text(value, color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
    }
}
@Composable private fun WaveformView(label: String, data: FloatArray, offset: Int, tint: Color) { Row(verticalAlignment = Alignment.CenterVertically) { Text(label, color = Muted, fontSize = 9.sp, modifier = Modifier.width(86.dp)); Canvas(Modifier.weight(1f).height(48.dp).clip(RoundedCornerShape(5.dp))) { drawRect(Color(0xFF1B2529)); val n = minOf(512, data.size - offset); if (n > 1) { val path = androidx.compose.ui.graphics.Path(); for (i in 0 until n) { val x = size.width * i / (n - 1).toFloat(); val y = size.height * (0.5f - data[offset + i].coerceIn(-1f, 1f) * 0.45f); if (i == 0) path.moveTo(x, y) else path.lineTo(x, y) }; drawPath(path, tint, style = androidx.compose.ui.graphics.drawscope.Stroke(width = 1.5.dp.toPx())) } } } }
private fun dbText(level: Float): String = "%.1f dB".format(if (level <= 0.000001f) -60f else (20f * kotlin.math.log10(level.coerceIn(0.000001f, 1f))).coerceAtLeast(-60f))
private fun limiterReleaseStatus(valueMs: Float): String = if (valueMs >= 1000f) "%.2f s".format(valueMs / 1000f) else "%.1f ms".format(valueMs)
@Composable private fun RoutingPanel(input: InputSource, onInput: (InputSource) -> Unit, output: OutputSource, onOutput: (OutputSource) -> Unit, channelPairs: List<ChannelPair>, selectedPair: Int, onPair: (Int) -> Unit) { Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth()) { Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) { SectionTitle("路由", "I/O ROUTING"); Text("输入源", color = Muted, fontSize = 12.sp); ChoiceRow(InputSource.values().toList(), input, onInput); if (input == InputSource.USB) { Text("输入通道对", color = Muted, fontSize = 12.sp); ChoiceRow(channelPairs, channelPairs.firstOrNull { it.index == selectedPair } ?: channelPairs.first(), { onPair(it.index) }); Text("USB 多通道会以所选立体声通道对进入 DSP，干声录音保留左右声道。", color = Muted, fontSize = 11.sp) }; Text("输出目标", color = Muted, fontSize = 12.sp); ChoiceRow(OutputSource.values().toList(), output, onOutput); if (output == OutputSource.BLUETOOTH) Text("蓝牙链路通常带来 150–200 ms 延迟，建议使用有线或 USB 输出。", color = Amber, fontSize = 11.sp) } } }
@Composable private fun <T> ChoiceRow(items: List<T>, selected: T, onSelect: (T) -> Unit) { Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) { items.forEach { item -> val label = when (item) { is InputSource -> item.label; is OutputSource -> item.label; is ChannelPair -> item.label; is Int -> if (item < 1000) "$item samples" else if (item % 1000 == 0) "${item / 1000} kHz" else "${item / 1000f} kHz"; else -> item.toString() }; FilterChip(selected = selected == item, onClick = { onSelect(item) }, label = { Text(label, fontSize = 12.sp) }, leadingIcon = { if (item is InputSource || item is OutputSource) Icon(if (item is InputSource && item == InputSource.BUILT_IN) Icons.Outlined.Mic else if (item is OutputSource && item == OutputSource.NONE) Icons.Outlined.VolumeOff else if (item is OutputSource && item == OutputSource.BLUETOOTH) Icons.Outlined.Bluetooth else if (item is OutputSource) Icons.Outlined.Headphones else Icons.Outlined.Usb, null, modifier = Modifier.size(16.dp)) }) } } }

@Composable private fun RoutingPanel2(
    input: InputSource,
    onInput: (InputSource) -> Unit,
    output: OutputSource,
    onOutput: (OutputSource) -> Unit,
    systemInputDevices: List<AudioDeviceChoice>,
    selectedSystemInput: String,
    onSystemInput: (String) -> Unit,
    systemOutputDevices: List<AudioDeviceChoice>,
    selectedSystemOutput: String,
    onSystemOutput: (String) -> Unit,
    usbHostDevices: List<AudioDeviceChoice>,
    selectedUsbInputDevice: String,
    onUsbInputDevice: (String) -> Unit,
    selectedUsbOutputDevice: String,
    onUsbOutputDevice: (String) -> Unit,
    wifiOutput: Boolean,
    onWifiOutput: (Boolean) -> Unit,
    channelPairs: List<ChannelPair>,
    selectedPair: Int,
    onPair: (Int) -> Unit,
    routeNotice: String?
) {
    Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            SectionTitle("路由", "I/O ROUTING")
            Text("输入源", color = Muted, fontSize = 12.sp)
            ChoiceRow(InputSource.values().toList(), input, onInput)
            if (input == InputSource.BUILT_IN) {
                DeviceChoiceRow("输入设备", systemInputDevices, selectedSystemInput, onSystemInput)
            }
            if (input == InputSource.USB) {
                DeviceChoiceRow("USB 输入设备", usbHostDevices, selectedUsbInputDevice, onUsbInputDevice)
                Text("输入通道对", color = Muted, fontSize = 12.sp)
                ChoiceRow(channelPairs, channelPairs.firstOrNull { it.index == selectedPair } ?: channelPairs.first()) { onPair(it.index) }
                Text("USB 多通道以所选立体声通道对进入 DSP。", color = Muted, fontSize = 11.sp)
            }
            Text("本地输出", color = Muted, fontSize = 12.sp)
            ChoiceRow(OutputSource.values().filter { it != OutputSource.WIFI }, output, onOutput)
            if (output == OutputSource.SPEAKER) {
                DeviceChoiceRow("输出设备", systemOutputDevices, selectedSystemOutput, onSystemOutput)
            }
            if (output == OutputSource.USB) {
                DeviceChoiceRow("USB 输出设备", usbHostDevices, selectedUsbOutputDevice, onUsbOutputDevice)
                if (input == InputSource.USB)
                    Text("输入、输出可选择不同 USB 设备；建议开启输入设备时钟校正。", color = Muted, fontSize = 11.sp)
            }
            if (output == OutputSource.BLUETOOTH) Text("蓝牙通常带来 150–200 ms 延迟，建议使用有线或 USB。", color = Amber, fontSize = 11.sp)
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                Column(Modifier.weight(1f)) {
                    Text("Wi-Fi 输出", color = Color.White, fontWeight = FontWeight.SemiBold, fontSize = 13.sp)
                    Text(if (input == InputSource.WIFI) "Wi-Fi 接收端启用时暂停网络发送" else if (wifiOutput) "处理后的音频同时发送到网络" else "可与本地扬声器或 USB 输出同时使用", color = Muted, fontSize = 11.sp)
                }
                Switch(checked = wifiOutput, onCheckedChange = onWifiOutput, enabled = input != InputSource.WIFI)
            }
            if (!routeNotice.isNullOrBlank()) Text(routeNotice, color = Amber, fontSize = 11.sp)
        }
    }
}

@Composable private fun DeviceChoiceRow(
    title: String,
    devices: List<AudioDeviceChoice>,
    selectedKey: String,
    onSelect: (String) -> Unit
) {
    val visibleDevices = if (devices.any { it.key == selectedKey }) devices
    else devices + AudioDeviceChoice(selectedKey, "已选择设备（当前未连接）")
    Text(title, color = Muted, fontSize = 12.sp)
    Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        visibleDevices.forEach { device ->
            FilterChip(
                selected = device.key == selectedKey,
                onClick = { onSelect(device.key) },
                label = { Text(device.label, fontSize = 11.sp, maxLines = 1) }
            )
        }
    }
}
@Composable private fun EnginePanel(rate: Int, onRate: (Int) -> Unit, buffer: Int, onBuffer: (Int) -> Unit, active: Boolean) { Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth()) { Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) { SectionTitle("引擎", "AUDIO ENGINE"); Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) { Text("采样率", color = Muted, fontSize = 12.sp); Text(if (rate % 1000 == 0) "${rate / 1000} kHz" else "${rate / 1000f} kHz", color = Color.White, fontSize = 12.sp, fontWeight = FontWeight.SemiBold) }; ChoiceRow(listOf(44_100, 48_000, 96_000), rate, onRate); Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) { Text("缓冲区", color = Muted, fontSize = 12.sp); Text("$buffer samples  ·  ${(buffer * 1000f / rate).toInt()} ms", color = Color.White, fontSize = 12.sp) }; ChoiceRow(listOf(128, 256, 512), buffer, onBuffer); Text(if (active) "音频线程优先级：REALTIME  ·  目标往返延迟 ≤ 30 ms" else "启动后将优先使用低延迟音频路径", color = if (active) Teal else Muted, fontSize = 11.sp) } } }
@Composable private fun EffectSlider(title: String, hint: String, value: Float, range: ClosedFloatingPointRange<Float>, onChange: (Float) -> Unit, readout: String) { Column { Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) { Column { Text(title, color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.SemiBold); Text(hint, color = Muted, fontSize = 10.sp) }; Text(readout, color = Teal, fontSize = 12.sp, fontWeight = FontWeight.Bold) }; Slider(value = value, onValueChange = onChange, valueRange = range, modifier = Modifier.height(32.dp)) } }
@Composable private fun SectionTitle(title: String, code: String) { Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) { Text(title, color = Color.White, fontWeight = FontWeight.Bold); Text(code, color = Muted, fontSize = 10.sp, letterSpacing = .8.sp) } }
