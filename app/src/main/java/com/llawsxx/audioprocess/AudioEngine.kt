package com.llawsxx.audioprocess

import android.content.BroadcastReceiver
import android.content.Context
import android.content.ContentValues
import android.content.ContentResolver
import android.content.Intent
import android.content.IntentFilter
import android.app.PendingIntent
import android.media.AudioDeviceInfo
import android.media.AudioDeviceCallback
import android.media.AudioManager
import android.net.wifi.WifiManager
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import android.provider.MediaStore
import android.provider.OpenableColumns
import android.net.Uri
import android.os.Environment
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import java.io.File
import android.os.ParcelFileDescriptor
import kotlin.math.roundToInt
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.withContext

class AudioEngine(private val context: Context) {
    private val wifiConfigurationFailureNotice = "Wi-Fi 音频配置失败，所选 Wi-Fi 路由未生效"
    private val usbVolumeFailureNotice = "USB 音频设备不支持主音量控制，或音量命令发送失败"
    private val systemVolumeFailureNotice = "系统媒体音量调节失败"
    private val audioManager = context.getSystemService(Context.AUDIO_SERVICE) as AudioManager
    private val routeHandler = Handler(Looper.getMainLooper())
    private val usbAutoPermissionAction = "${context.packageName}.USB_AUDIO_PERMISSION_AUTO"
    @Volatile private var activeInputDeviceId = -1
    @Volatile private var activeOutputDeviceId = -1
    @Volatile private var bluetoothRouted = false
    private var observedBluetoothDeviceId = Int.MIN_VALUE
    private var bluetoothRetryCount = 0
    private var nextBluetoothRetryAtMs = 0L
    @Volatile private var networkRole = 0
    @Volatile private var wifiFallbackActive = false
    @Volatile private var wifiReconnectCount = 0
    @Volatile private var wifiReconnectPending = false
    @Volatile private var displayedWifiErrorNotice: String? = null
    @Volatile var wifiInputTimeoutMs = 1_000
    @Volatile var wifiClockCorrectionEnabled = false
    @Volatile var wifiClockCorrectionPpm = 100
    @Volatile var wifiLowLatencyEnabled = false
    @Volatile var wifiQosEnabled = false
    @Volatile var wifiRetransmitEnabled = true
    @Volatile var wifiDynamicBufferEnabled = true
    @Volatile var wifiManualBufferBias = 0.5f
    @Volatile var wifiOpusFrameMs = 20
    @Volatile var wifiOpusProfile = 0
    @Volatile var routeNotice: String? = null
        private set
    private val deviceCallback = if (Build.VERSION.SDK_INT >= 23) object : AudioDeviceCallback() {
        override fun onAudioDevicesAdded(addedDevices: Array<out AudioDeviceInfo>?) { scheduleRouteRefresh() }
        override fun onAudioDevicesRemoved(removedDevices: Array<out AudioDeviceInfo>?) { scheduleRouteRefresh() }
    } else null
    private val usbDeviceReceiver = object : BroadcastReceiver() {
        override fun onReceive(receiverContext: Context?, intent: Intent?) {
            when (intent?.action) {
                UsbManager.ACTION_USB_DEVICE_ATTACHED -> {
                    if (!requestUsbHostPermissionIfNeeded()) scheduleRouteRefresh()
                }
                UsbManager.ACTION_USB_DEVICE_DETACHED -> scheduleRouteRefresh()
                usbAutoPermissionAction -> {
                    usbPermissionPendingDeviceName = null
                    if (intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false) && isRunning) {
                        if (!requestUsbHostPermissionIfNeeded()) {
                            routeHandler.removeCallbacks(routeRestart)
                            routeHandler.post(routeRestart)
                        }
                    } else scheduleRouteRefresh()
                }
            }
        }
    }

    init {
        if (Build.VERSION.SDK_INT >= 23)
            deviceCallback?.let { audioManager.registerAudioDeviceCallback(it, routeHandler) }
        val usbFilter = IntentFilter().apply {
            addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED)
            addAction(UsbManager.ACTION_USB_DEVICE_DETACHED)
            addAction(usbAutoPermissionAction)
        }
        if (Build.VERSION.SDK_INT >= 33)
            context.registerReceiver(usbDeviceReceiver, usbFilter, Context.RECEIVER_EXPORTED)
        else {
            @Suppress("DEPRECATION")
            context.registerReceiver(usbDeviceReceiver, usbFilter)
        }
    }
    @Volatile var inputSource = InputSource.BUILT_IN
        internal set
    @Volatile var builtInMicSource = BuiltInMicSource.DEFAULT
        private set
    @Volatile var inputClockCorrectionEnabled = true
        private set
    @Volatile var systemInputDeviceKey = SYSTEM_DEVICE_BUILTIN_INPUT
    @Volatile var systemOutputDeviceKey = SYSTEM_DEVICE_BUILTIN_OUTPUT
    @Volatile var usbInputDeviceKey = USB_HOST_DEVICE_AUTO
    @Volatile var usbOutputDeviceKey = USB_HOST_DEVICE_AUTO
    @Volatile var deviceSwitchInProgress = false
        private set
    private var lastWorkingSystemInputDeviceKey = SYSTEM_DEVICE_BUILTIN_INPUT
    private var lastWorkingSystemOutputDeviceKey = SYSTEM_DEVICE_BUILTIN_OUTPUT
    private var lastWorkingUsbInputDeviceKey = USB_HOST_DEVICE_AUTO
    private var lastWorkingUsbOutputDeviceKey = USB_HOST_DEVICE_AUTO
    private var observedUsbInputDeviceName: String? = null
    private var observedUsbOutputDeviceName: String? = null
    private var usbPermissionPendingDeviceName: String? = null
    @Volatile var toneWaveform = 0
    @Volatile var toneMusic = 0
    @Volatile private var wavFileName = ""
    @Volatile var toneChannels = 0
    @Volatile var toneFrequency = 1000f
    @Volatile var toneFrequency2 = 20000f
    @Volatile var toneDurationSeconds = 10f
    @Volatile var toneClickIntervalMs = 1000f
    @Volatile var toneLevel = .25f
    @Volatile var outputSource = OutputSource.SPEAKER
        internal set
    @Volatile var outputVolumePercent = 100
    @Volatile var usbOutputHostActive = false
        private set
    @Volatile var sampleRate = 48_000; @Volatile var bufferFrames = 256; @Volatile var inputPair = 0
    @Volatile var outputSampleRate = 48_000
        private set
    @Volatile var usbInputRate = 48_000
        private set
    @Volatile var usbOutputRate = 48_000
        private set
    @Volatile var usbInputBitDepth = 16
        private set
    @Volatile var usbOutputBitDepth = 16
        private set
    @Volatile var usbOutputDitherEnabled = true
    @Volatile var usbInputBurstPackets = 8
        private set
    @Volatile var usbOutputBurstPackets = 8
        private set
    @Volatile var usbInputBufferMaxMs = 20
        private set
    @Volatile var systemOutputBufferMaxMs = 40
        private set
    @Volatile var systemInputBufferMaxMs = 20
        private set
    @Volatile var eqBands = defaultEqBands()
    @Volatile var exciterEnabled = false
    @Volatile var exciterSettings = HarmonicExciterSettings()
    @Volatile var dynamicsEnabled = false
    @Volatile var dynamicsSettings = DynamicsSettings()
    private var configuredDynamics: Pair<Boolean, DynamicsSettings>? = null
    @Volatile var reverbRoom = 42f; @Volatile var reverbDecay = 1.8f; @Volatile var reverbDamping = 35f; @Volatile var reverbMix = .18f
    @Volatile var limiterInputGain = 0f; @Volatile var limiterThreshold = -.5f; @Volatile var limiterRelease = 80f; @Volatile var limiterCeiling = -.5f; @Volatile var limiterLookAhead = 1f; @Volatile var limiterAdaptiveRelease = false
    @Volatile var loudnessTarget = -16f; @Volatile var loudnessLra = 7f; @Volatile var loudnessTruePeak = -1f; @Volatile var loudnessBoostOnly = false; @Volatile var loudnessLookAhead = 5f; @Volatile var loudnessUpdateIntervalMs = 1000f
    @Volatile var peakNormalizationEnabled = false
    @Volatile var peakNormalizationSettings = PeakNormalizationSettings()
    @Volatile var dspEnabled = false; @Volatile var eqEnabled = true; @Volatile var reverbEnabled = true; @Volatile var limiterEnabled = true; @Volatile var loudnessEnabled = true
    private var wifiLowLatencyLock: WifiManager.WifiLock? = null
    @Volatile var isRunning = false; private set
    @Volatile var isRecording = false; private set
    @Volatile var lastError: String? = null; private set
    private data class RecordingTarget(val dryUri: android.net.Uri?, val wetUri: android.net.Uri?, val dryPfd: ParcelFileDescriptor, val wetPfd: ParcelFileDescriptor)
    private var recordingTarget: RecordingTarget? = null
    private val recordingHealthMonitor = object : Runnable {
        override fun run() {
            if (!isRecording) return
            if (NativeAudio.recordingError() != 0) setRecording(false)
            else routeHandler.postDelayed(this, 250)
        }
    }
    private val usbConnections = UsbHostConnections<UsbDeviceConnection> { it.close() }
    private fun socketErrorText(error: Int): String = when (error) {
        13 -> "权限不足"
        98 -> "地址或端口已被占用"
        99 -> "本机不存在该 IP 地址"
        101 -> "网络不可达"
        110 -> "连接超时"
        111 -> "连接被拒绝"
        113 -> "找不到到目标主机的路由"
        else -> "系统错误 $error"
    }
    private fun codecName(value: Int): String = when (value) { 0 -> "PCM"; 1 -> "AAC"; 2 -> "Opus"; else -> "未知($value)" }
    private fun nativeWifiError(): Pair<Int, String?> {
        val info = runCatching { NativeAudio.networkErrorInfo() }.getOrDefault(IntArray(0))
        val code = info.getOrElse(0) { 0 }
        val actual = info.getOrElse(1) { 0 }
        val expected = info.getOrElse(2) { 0 }
        val message = when (code) {
            0 -> null
            1 -> "Wi-Fi 配置失败：收发角色参数无效（$actual）"
            2 -> "Wi-Fi 配置失败：传输协议参数无效（$actual）"
            3 -> "Wi-Fi 配置失败：编码参数无效（$actual）"
            4 -> "Wi-Fi 配置失败：不支持 $actual Hz 采样率"
            5 -> "Wi-Fi 配置失败：IP 地址格式无效"
            6 -> "Wi-Fi 配置失败：端口必须在 1–65535 之间（当前 $actual）"
            7 -> "Wi-Fi 配置失败：AAC 初始化失败（${actual} Hz，${expected} bps）"
            8 -> "Wi-Fi 配置失败：无法创建网络套接字（${socketErrorText(actual)}）"
            9 -> "Wi-Fi 配置失败：端口 $actual 已被占用"
            10 -> "Wi-Fi 配置失败：无法绑定端口 $actual（${socketErrorText(expected)}）"
            11 -> "Wi-Fi 配置失败：无法监听端口 $actual（${socketErrorText(expected)}）"
            12 -> "Wi-Fi 输出连接端口 $expected 失败（${socketErrorText(actual)}）"
            13 -> "Wi-Fi 输入已建立 TCP 连接，但尚未收到完整音频数据"
            20 -> "Wi-Fi 数据包过短（收到 $actual 字节，至少需要 $expected 字节）"
            21 -> "Wi-Fi 协议标识不匹配：对端不是本应用的音频协议"
            22 -> "Wi-Fi 协议版本不一致（发送端 v$actual，接收端 v$expected）"
            23 -> "Wi-Fi 编码不一致（发送端 ${codecName(actual)}，接收端 ${codecName(expected)}）"
            24 -> "Wi-Fi 声道数不一致（发送端 $actual，接收端 $expected）"
            25 -> "Wi-Fi 采样率不一致（发送端 $actual Hz，接收端 $expected Hz）"
            26 -> "Wi-Fi 音频帧长不一致（发送端 $actual，接收端 $expected）"
            27 -> if (actual > 0) "Wi-Fi PCM 位深/格式不一致（发送端每样本 $actual 字节，接收端要求 Float32/$expected 字节）" else "Wi-Fi PCM 数据布局不一致（接收端要求 Float32）"
            28 -> "Wi-Fi AAC 数据长度异常（收到 $actual 字节，上限 $expected 字节）"
            29 -> "Wi-Fi AAC 解码失败（返回 $actual，期望 $expected 帧）"
            30 -> "Wi-Fi TCP 包长度字段异常（$actual 字节，上限 $expected 字节）"
            31 -> "Wi-Fi 接收失败（${socketErrorText(actual)}）"
            32 -> "Wi-Fi 发送端已断开连接"
            33 -> "Wi-Fi 配置失败：Opus 初始化失败（${actual} Hz，${expected} bps）"
            34 -> "Wi-Fi Opus 数据长度异常（收到 $actual 字节，上限 $expected 字节）"
            35 -> "Wi-Fi Opus 解码失败（返回 $actual，期望 $expected 帧）"
            else -> "Wi-Fi 音频错误（代码 $code，详情 $actual/$expected）"
        }
        return code to message
    }
    private fun showWifiError(message: String) {
        displayedWifiErrorNotice = message
        routeNotice = message
    }
    private fun clearDisplayedWifiError() {
        val displayed = displayedWifiErrorNotice
        if (displayed != null && routeNotice == displayed) routeNotice = null
        displayedWifiErrorNotice = null
    }
    fun configureNetwork(role: Int, transport: Int, codec: Int, bitrate: Int, host: String, port: Int, packetDurationMs: Int, minBufferMs: Int, maxBufferMs: Int, maxHoldMs: Int): Boolean {
        val previousNetworkRole = networkRole
        NativeAudio.configureNetworkOpus(wifiOpusFrameMs, when (wifiOpusProfile) {
            1 -> 2048
            2 -> 2051
            else -> 2049
        })
        val configured = NativeAudio.configureNetwork(role, transport, codec, sampleRate, bitrate, host, port, packetDurationMs, minBufferMs, maxBufferMs, maxHoldMs)
        val nativeError = nativeWifiError()
        if (!configured) NativeAudio.clearNetwork()
        NativeAudio.configureNetworkClockCorrection(configured && wifiClockCorrectionEnabled && role == 2)
        NativeAudio.configureNetworkClockCorrectionLimitPpm(wifiClockCorrectionPpm)
        NativeAudio.configureNetworkTargetBuffer(wifiDynamicBufferEnabled, (wifiManualBufferBias.coerceIn(0f, 1f) * 1000f).roundToInt())
        NativeAudio.configureNetworkQos(configured && wifiQosEnabled)
        NativeAudio.configureNetworkRetransmit(wifiRetransmitEnabled)
        networkRole = if (configured) role else 0
        if (role != 1) { wifiReconnectCount = 0; wifiReconnectPending = false }
        if (!configured) showWifiError(nativeError.second ?: wifiConfigurationFailureNotice)
        else if (nativeError.first == 0) clearDisplayedWifiError()
        if (isRunning) applyWifiLowLatencyLock()
        if (isRunning && inputSource == InputSource.WIFI && previousNetworkRole != networkRole) {
            routeNotice = if (networkRole == 2) "Wi-Fi 输入已恢复，正在重新连接音频流" else "Wi-Fi 输入不可用，正在切换音频流"
            routeHandler.removeCallbacks(routeRestart)
            routeHandler.post(routeRestart)
        }
        return configured
    }
    fun configureWifiBufferTarget(dynamic: Boolean, bias: Float) {
        wifiDynamicBufferEnabled = dynamic
        wifiManualBufferBias = bias.coerceIn(0f, 1f)
        if (NativeAudio.available) {
            NativeAudio.configureNetworkTargetBuffer(dynamic, (wifiManualBufferBias * 1000f).roundToInt())
        }
    }
    fun configureWifiOpus(frameMs: Int, profile: Int) {
        wifiOpusFrameMs = frameMs.coerceIn(5, 60)
        wifiOpusProfile = profile.coerceIn(0, 2)
        if (NativeAudio.available) NativeAudio.configureNetworkOpus(wifiOpusFrameMs, when (wifiOpusProfile) {
            1 -> 2048
            2 -> 2051
            else -> 2049
        })
    }
    fun configureWifiLowLatency(enabled: Boolean) {
        wifiLowLatencyEnabled = enabled
        if (isRunning) applyWifiLowLatencyLock()
    }
    fun configureWifiQos(enabled: Boolean) {
        wifiQosEnabled = enabled
        if (NativeAudio.available) NativeAudio.configureNetworkQos(enabled && networkRole != 0)
    }
    fun configureWifiRetransmit(enabled: Boolean) {
        wifiRetransmitEnabled = enabled
        if (NativeAudio.available) NativeAudio.configureNetworkRetransmit(enabled)
    }
    private fun applyWifiLowLatencyLock() {
        if (!wifiLowLatencyEnabled || networkRole == 0 || Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) {
            wifiLowLatencyLock?.let { if (it.isHeld) it.release() }
            return
        }
        runCatching {
            val manager = context.getSystemService(Context.WIFI_SERVICE) as WifiManager
            val lock = wifiLowLatencyLock ?: manager.createWifiLock(
                WifiManager.WIFI_MODE_FULL_LOW_LATENCY,
                "${context.packageName}:WlanLowLatency"
            ).also {
                it.setReferenceCounted(false)
                wifiLowLatencyLock = it
            }
            if (!lock.isHeld) lock.acquire()
        }.onFailure {
            wifiLowLatencyLock = null
        }
    }
    private fun releaseWifiLowLatencyLock() {
        wifiLowLatencyLock?.let { if (it.isHeld) it.release() }
        wifiLowLatencyLock = null
    }
    fun clearNetwork() {
        NativeAudio.clearNetwork()
        NativeAudio.configureNetworkClockCorrection(false)
        networkRole = 0
        applyWifiLowLatencyLock()
        wifiFallbackActive = false
        wifiReconnectCount = 0
        wifiReconnectPending = false
        displayedWifiErrorNotice = null
        if (routeNotice?.startsWith("Wi-Fi ") == true) routeNotice = null
    }
    fun configureUsbOutputBuffer(maxBufferMs: Int) {
        if (!NativeAudio.available) return
        NativeAudio.configureUsbOutputBuffer(maxBufferMs.coerceIn(5, 200))
    }
    fun configureUsbInputBuffer(maxBufferMs: Int) {
        val normalized = maxBufferMs.coerceIn(5, 200)
        usbInputBufferMaxMs = normalized
        if (NativeAudio.available) NativeAudio.configureUsbInputBuffer(normalized)
    }
    fun configureUsbOutputDither(enabled: Boolean) {
        usbOutputDitherEnabled = enabled
        if (NativeAudio.available) NativeAudio.configureUsbOutputDither(enabled)
    }
    fun configureInputClockCorrection(enabled: Boolean) {
        inputClockCorrectionEnabled = enabled
        if (NativeAudio.available) NativeAudio.configureInputClockCorrection(enabled)
    }
    fun configureBuiltInMicSource(source: BuiltInMicSource) {
        val supportedSource = BuiltInMicSource.fromName(source.name, Build.VERSION.SDK_INT)
        if (builtInMicSource == supportedSource) return
        builtInMicSource = supportedSource
        if (isRunning && inputSource == InputSource.BUILT_IN) {
            routeNotice = "正在切换内置麦克风音频来源"
            routeHandler.removeCallbacks(routeRestart)
            routeHandler.post(routeRestart)
        }
    }
    fun configureDeviceSelection(inputKey: String, outputKey: String, usbInputKey: String, usbOutputKey: String) {
        val changed = systemInputDeviceKey != inputKey ||
            systemOutputDeviceKey != outputKey || usbInputDeviceKey != usbInputKey || usbOutputDeviceKey != usbOutputKey
        systemInputDeviceKey = inputKey
        systemOutputDeviceKey = outputKey
        usbInputDeviceKey = usbInputKey
        usbOutputDeviceKey = usbOutputKey
        if (changed && isRunning) {
            routeNotice = "正在切换音频设备"
            routeHandler.removeCallbacks(routeRestart)
            routeHandler.post(routeRestart)
        }
    }
    fun configureAudioFormat(requestedSampleRate: Int, requestedOutputSampleRate: Int, requestedUsbInputBitDepth: Int, requestedUsbOutputBitDepth: Int) {
        val normalizedRate = requestedSampleRate.takeIf { it == 44_100 || it == 48_000 || it == 96_000 } ?: 48_000
        val normalizeRate = { value: Int -> value.takeIf { it == 44_100 || it == 48_000 || it == 96_000 } ?: 48_000 }
        val normalizeBits = { value: Int -> value.takeIf { it == 16 || it == 24 || it == 32 } ?: 16 }
        val normalizedOutputRate = normalizeRate(requestedOutputSampleRate)
        val normalizedInputBits = normalizeBits(requestedUsbInputBitDepth)
        val normalizedOutputBits = normalizeBits(requestedUsbOutputBitDepth)
        val rateChanged = sampleRate != normalizedRate
        val outputRateChanged = outputSampleRate != normalizedOutputRate
        val usbBitDepthChanged = usbInputBitDepth != normalizedInputBits || usbOutputBitDepth != normalizedOutputBits
        sampleRate = normalizedRate
        outputSampleRate = normalizedOutputRate
        usbInputRate = normalizedRate
        usbOutputRate = normalizedOutputRate
        usbInputBitDepth = normalizedInputBits
        usbOutputBitDepth = normalizedOutputBits
        if (isRunning && (rateChanged || outputRateChanged || (usbBitDepthChanged && (inputSource == InputSource.USB || outputSource == OutputSource.USB)))) {
            routeNotice = "正在应用新的音频格式"
            routeHandler.removeCallbacks(routeRestart)
            routeHandler.post(routeRestart)
        }
    }
    fun configureAudioFormat(requestedSampleRate: Int, requestedUsbBitDepth: Int) = configureAudioFormat(requestedSampleRate, requestedSampleRate, requestedUsbBitDepth, requestedUsbBitDepth)
    fun configureUsbBursts(inputPackets: Int, outputPackets: Int) {
        fun normalize(value: Int) = value.takeIf { it == 1 || it == 2 || it == 4 || it == 8 || it == 16 || it == 24  || it == 32  || it == 48  || it == 64  || it == 128 } ?: 8
        val normalizedInput = normalize(inputPackets)
        val normalizedOutput = normalize(outputPackets)
        if (usbInputBurstPackets == normalizedInput && usbOutputBurstPackets == normalizedOutput) return
        usbInputBurstPackets = normalizedInput
        usbOutputBurstPackets = normalizedOutput
        if (isRunning && (inputSource == InputSource.USB || outputSource == OutputSource.USB)) {
            restartStreamsForRouteChange()
        }
    }
    fun configureSystemOutputBuffer(maxMs: Int) {
        val normalized = maxMs.coerceIn(5, 200)
        systemOutputBufferMaxMs = normalized
        if (NativeAudio.available) NativeAudio.configureOutputBufferMaxMs(normalized)
    }
    fun configureSystemInputBuffer(maxMs: Int) {
        val normalized = maxMs.coerceIn(5, 200)
        systemInputBufferMaxMs = normalized
        if (NativeAudio.available) NativeAudio.configureInputBufferMaxMs(normalized)
    }
    fun setOutputVolumePercent(percent: Int): Boolean {
        val normalized = percent.coerceIn(0, 100)
        val useUsbVolume = outputSource == OutputSource.USB && isRunning &&
            NativeAudio.routeInfo().getOrElse(1) { -1 } == -4
        val applied = if (useUsbVolume) {
            NativeAudio.available && NativeAudio.setUsbVolume(normalized)
        } else {
            runCatching {
                val max = audioManager.getStreamMaxVolume(AudioManager.STREAM_MUSIC)
                val level = (max * normalized / 100f).roundToInt().coerceIn(0, max)
                audioManager.setStreamVolume(AudioManager.STREAM_MUSIC, level, 0)
                true
            }.getOrDefault(false)
        }
        if (!applied) routeNotice = if (useUsbVolume) usbVolumeFailureNotice else systemVolumeFailureNotice
        else if (routeNotice == usbVolumeFailureNotice || routeNotice == systemVolumeFailureNotice) routeNotice = null
        return applied
    }
    fun systemVolumePercent(): Int = runCatching {
        val max = audioManager.getStreamMaxVolume(AudioManager.STREAM_MUSIC)
        if (max <= 0) 0 else (audioManager.getStreamVolume(AudioManager.STREAM_MUSIC) * 100f / max).roundToInt().coerceIn(0, 100)
    }.getOrDefault(0)
    fun availableSystemInputDevices(): List<AudioDeviceChoice> {
        val devices = audioManager.getDevices(AudioManager.GET_DEVICES_INPUTS).toList()
        val choices = mutableListOf(
            AudioDeviceChoice(SYSTEM_DEVICE_BUILTIN_INPUT, "内置麦克风（自动选择）"),
            AudioDeviceChoice(SYSTEM_DEVICE_DEFAULT, "系统默认输入")
        )
        devices.forEach { choices += AudioDeviceChoice(systemAudioDeviceKey(it), systemAudioDeviceLabel(it)) }
        return choices.distinctBy { it.key }
    }
    fun availableSystemOutputDevices(): List<AudioDeviceChoice> {
        val devices = audioManager.getDevices(AudioManager.GET_DEVICES_OUTPUTS).toList()
        val choices = mutableListOf(
            AudioDeviceChoice(SYSTEM_DEVICE_BUILTIN_OUTPUT, "内置扬声器"),
            AudioDeviceChoice(SYSTEM_DEVICE_DEFAULT, "系统默认输出")
        )
        devices.filter { it.type != AudioDeviceInfo.TYPE_BUILTIN_SPEAKER && !isBluetoothOutput(it) }
            .forEach { choices += AudioDeviceChoice(systemAudioDeviceKey(it), systemAudioDeviceLabel(it)) }
        return choices.distinctBy { it.key }
    }
    fun availableUsbHostDevices(): List<AudioDeviceChoice> {
        val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager
        return listOf(AudioDeviceChoice(USB_HOST_DEVICE_AUTO, "自动选择 USB 声卡")) +
            usbAudioDevices(manager).map { AudioDeviceChoice(usbHostDeviceKey(it), usbHostDeviceLabel(it)) }
    }
    private fun resolveSystemInputDevice(): AudioDeviceInfo? {
        val devices = audioManager.getDevices(AudioManager.GET_DEVICES_INPUTS)
        return when (systemInputDeviceKey) {
            SYSTEM_DEVICE_DEFAULT -> null
            SYSTEM_DEVICE_BUILTIN_INPUT -> devices.firstOrNull { it.type == AudioDeviceInfo.TYPE_BUILTIN_MIC }
            else -> devices.firstOrNull { systemAudioDeviceKey(it) == systemInputDeviceKey }
        }
    }
    private fun resolveSystemOutputDevice(): AudioDeviceInfo? {
        val devices = audioManager.getDevices(AudioManager.GET_DEVICES_OUTPUTS)
        return when (systemOutputDeviceKey) {
            SYSTEM_DEVICE_DEFAULT -> null
            SYSTEM_DEVICE_BUILTIN_OUTPUT -> devices.firstOrNull { it.type == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER }
            else -> devices.firstOrNull { systemAudioDeviceKey(it) == systemOutputDeviceKey }
        }
    }
    private fun selectedUsbAudioDevices(): Pair<UsbDevice?, UsbDevice?> {
        val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager
        val inputDevice = if (inputSource == InputSource.USB) findUsbAudioDevice(manager, usbInputDeviceKey) else null
        val outputDevice = if (outputSource == OutputSource.USB) findUsbAudioDevice(manager, usbOutputDeviceKey) else null
        return UsbHostDeviceSelection(usbInputDeviceKey, usbOutputDeviceKey).resolve(inputDevice, outputDevice, ::usbHostDeviceKey)
    }
    private fun requestUsbHostPermissionIfNeeded(): Boolean {
        if (!isRunning || (inputSource != InputSource.USB && outputSource != OutputSource.USB)) return false
        val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager
        val (inputDevice, outputDevice) = selectedUsbAudioDevices()
        val devices = listOfNotNull(inputDevice, outputDevice).distinctBy { it.deviceName }
        val device = devices.firstOrNull { !manager.hasPermission(it) } ?: return false
        if (usbPermissionPendingDeviceName != null &&
            manager.deviceList.values.any { it.deviceName == usbPermissionPendingDeviceName }) return true
        usbPermissionPendingDeviceName = null
        val flags = PendingIntent.FLAG_UPDATE_CURRENT or
            if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0
        val permissionIntent = PendingIntent.getBroadcast(
            context, 1001, Intent(usbAutoPermissionAction).setPackage(context.packageName), flags
        )
        usbPermissionPendingDeviceName = device.deviceName
        return runCatching { manager.requestPermission(device, permissionIntent); true }.getOrElse {
            usbPermissionPendingDeviceName = null
            routeNotice = "无法申请 USB 音频设备授权"
            false
        }
    }
    private fun openUsbHostConnection(device: UsbDevice?): Int {
        if (device == null) return -1
        val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager
        if (!manager.hasPermission(device)) return -1
        val connection = runCatching {
            usbConnections.open(device.deviceName) { manager.openDevice(device) }
        }.getOrNull() ?: return -1
        return connection.fileDescriptor
    }
    private fun bluetoothOutputDevice(): AudioDeviceInfo? {
        return runCatching {
            audioManager.getDevices(AudioManager.GET_DEVICES_OUTPUTS)
                .filter { isBluetoothOutput(it) }
                .minByOrNull { bluetoothOutputPriority(it) }
        }.getOrNull()
    }
    private fun isBluetoothOutput(device: AudioDeviceInfo): Boolean {
        return device.type == AudioDeviceInfo.TYPE_BLUETOOTH_A2DP ||
            device.type == AudioDeviceInfo.TYPE_BLUETOOTH_SCO ||
            (Build.VERSION.SDK_INT >= 28 && device.type == AudioDeviceInfo.TYPE_HEARING_AID) ||
            (Build.VERSION.SDK_INT >= 31 && (device.type == AudioDeviceInfo.TYPE_BLE_HEADSET || device.type == AudioDeviceInfo.TYPE_BLE_SPEAKER))
    }
    private fun bluetoothOutputPriority(device: AudioDeviceInfo): Int = when (device.type) {
        AudioDeviceInfo.TYPE_BLUETOOTH_A2DP -> 0
        AudioDeviceInfo.TYPE_BLE_HEADSET, AudioDeviceInfo.TYPE_BLE_SPEAKER -> 1
        AudioDeviceInfo.TYPE_HEARING_AID -> 2
        else -> 3
    }
    private fun prepareBluetoothRoute(): Int {
        val device = bluetoothOutputDevice() ?: return -1
        if (Build.VERSION.SDK_INT >= 31) {
            runCatching {
                audioManager.availableCommunicationDevices.firstOrNull { it.id == device.id }
                    ?.let { audioManager.setCommunicationDevice(it) }
            }
        } else if (device.type == AudioDeviceInfo.TYPE_BLUETOOTH_SCO) {
            runCatching {
                audioManager.mode = AudioManager.MODE_IN_COMMUNICATION
                audioManager.startBluetoothSco()
                audioManager.isBluetoothScoOn = true
            }
        }
        bluetoothRouted = true
        return device.id
    }
    private fun clearBluetoothRoute() {
        if (!bluetoothRouted) return
        if (Build.VERSION.SDK_INT >= 31) runCatching { audioManager.clearCommunicationDevice() }
        else {
            runCatching {
                audioManager.isBluetoothScoOn = false
                audioManager.stopBluetoothSco()
                audioManager.mode = AudioManager.MODE_NORMAL
            }
        }
        bluetoothRouted = false
    }
    private val routeRefresh = Runnable {
        if (!isRunning) return@Runnable
        val inputId = when (inputSource) {
            InputSource.BUILT_IN -> resolveSystemInputDevice()?.id ?: -1
            InputSource.USB -> activeInputDeviceId
            else -> -1
        }
        val outputId = when (outputSource) {
            OutputSource.SPEAKER -> resolveSystemOutputDevice()?.id ?: -1
            OutputSource.USB -> activeOutputDeviceId
            OutputSource.BLUETOOTH -> bluetoothOutputDevice()?.id ?: -1
            else -> -1
        }
        val (usbInputDevice, usbOutputDevice) = selectedUsbAudioDevices()
        val usbInputChanged = inputSource == InputSource.USB && usbInputDevice?.deviceName != observedUsbInputDeviceName
        val usbOutputChanged = outputSource == OutputSource.USB && usbOutputDevice?.deviceName != observedUsbOutputDeviceName
        if (inputId != activeInputDeviceId || outputId != activeOutputDeviceId || usbInputChanged || usbOutputChanged)
            restartStreamsForRouteChange()
    }
    private val routeRestart = Runnable { if (isRunning) restartStreamsForRouteChange() }
    private val deviceRecovery = Runnable {
        start()
        deviceSwitchInProgress = false
        routeNotice = if (isRunning) {
            "设备切换失败，已恢复到之前可用的设备"
        } else {
            "设备切换失败，恢复原设备也失败：${lastError ?: "无法打开音频流"}"
        }
    }
    private val bluetoothRouteMonitor = object : Runnable {
        override fun run() {
            if (!isRunning || outputSource != OutputSource.BLUETOOTH) return
            val desiredDeviceId = bluetoothOutputDevice()?.id ?: -1
            if (desiredDeviceId != observedBluetoothDeviceId) {
                observedBluetoothDeviceId = desiredDeviceId
                bluetoothRetryCount = 0
                nextBluetoothRetryAtMs = 0L
            }

            val actualOutputDeviceId = NativeAudio.routeInfo().getOrElse(1) { -1 }
            if (desiredDeviceId != activeOutputDeviceId) {
                routeNotice = if (desiredDeviceId < 0) {
                    "蓝牙输出已断开，当前使用系统默认输出；设备恢复后将自动重连"
                } else {
                    "检测到蓝牙设备，正在自动重连"
                }
                restartStreamsForRouteChange()
                return
            }

            if (desiredDeviceId >= 0 && actualOutputDeviceId != desiredDeviceId) {
                val now = SystemClock.elapsedRealtime()
                if (bluetoothRetryCount < BLUETOOTH_ROUTE_RETRY_LIMIT && now >= nextBluetoothRetryAtMs) {
                    val retryDelayMs = (BLUETOOTH_ROUTE_RETRY_BASE_MS shl bluetoothRetryCount).coerceAtMost(BLUETOOTH_ROUTE_RETRY_MAX_MS)
                    bluetoothRetryCount++
                    nextBluetoothRetryAtMs = now + retryDelayMs
                    routeNotice = "蓝牙路由尚未生效，正在自动重连（$bluetoothRetryCount/$BLUETOOTH_ROUTE_RETRY_LIMIT）"
                    restartStreamsForRouteChange()
                    return
                }
            } else if (desiredDeviceId >= 0) {
                bluetoothRetryCount = 0
                nextBluetoothRetryAtMs = 0L
            }

            refreshRouteNotice()
            routeHandler.postDelayed(this, BLUETOOTH_MONITOR_INTERVAL_MS)
        }
    }
    private val wifiHealthMonitor = object : Runnable {
        override fun run() {
            if (!isRunning) return
            if (NativeAudio.usbHostFailed()) {
                routeNotice = "USB 声卡已断开，正在切换到系统默认输入/输出"
                restartStreamsForRouteChange()
                return
            }
            val inputStreamError = NativeAudio.inputInfo().getOrElse(12) { 0L }.toInt()
            val outputStreamError = NativeAudio.outputInfo().getOrElse(12) { 0L }.toInt()
            if (inputStreamError < 0 || outputStreamError < 0) {
                val failedSide = when {
                    inputStreamError < 0 && outputStreamError < 0 -> "输入和输出"
                    inputStreamError < 0 -> "输入"
                    else -> "输出"
                }
                val error = if (outputStreamError < 0) outputStreamError else inputStreamError
                routeNotice = "AAudio $failedSide 流已断开（错误码 $error），正在重新连接音频设备"
                restartStreamsForRouteChange()
                return
            }
            val nativeError = nativeWifiError()
            if (networkRole == 1) {
                if (nativeError.first == 8 || nativeError.first == 12) {
                    showWifiError("${nativeError.second}，正在自动重连")
                }
                val timeout = NativeAudio.networkOutputTimedOut(wifiInputTimeoutMs.coerceIn(100, 60_000))
                if (timeout && !wifiReconnectPending) {
                    wifiReconnectCount = (NativeAudio.networkOutputConnectAttempts() - 1).coerceAtLeast(1)
                    wifiReconnectPending = true
                    showWifiError("${nativeError.second ?: "Wi-Fi 输出超过 ${wifiInputTimeoutMs} ms 无法发送"}，第 ${wifiReconnectCount} 次重连中")
                }
                if (wifiReconnectPending) {
                    val attempts = (NativeAudio.networkOutputConnectAttempts() - 1).coerceAtLeast(1)
                    if (attempts > wifiReconnectCount) {
                        wifiReconnectCount = attempts
                        showWifiError("${nativeWifiError().second ?: "Wi-Fi 输出超过 ${wifiInputTimeoutMs} ms 无法发送"}，第 ${wifiReconnectCount} 次重连中")
                    }
                }
                if (wifiReconnectPending && NativeAudio.networkOutputConnected()) {
                    wifiReconnectPending = false
                    clearDisplayedWifiError()
                }
                if (!wifiReconnectPending && nativeError.first == 0 && NativeAudio.networkOutputConnected()) clearDisplayedWifiError()
            }
            if (inputSource == InputSource.WIFI && networkRole == 2) {
                val nativeErrorMessage = nativeError.second
                if (nativeError.first in 20..32 && nativeErrorMessage != null) showWifiError(nativeErrorMessage)
                val timedOut = NativeAudio.networkInputTimedOut(wifiInputTimeoutMs.coerceIn(100, 60_000))
                if (timedOut && !wifiFallbackActive) {
                    wifiFallbackActive = true
                    restartStreamsForRouteChange()
                    showWifiError("${nativeError.second ?: "Wi-Fi 输入超过 ${wifiInputTimeoutMs} ms 无数据"}，已自动切换到默认麦克风")
                    return
                }
                if (!timedOut && wifiFallbackActive) {
                    wifiFallbackActive = false
                    restartStreamsForRouteChange()
                    clearDisplayedWifiError()
                    routeNotice = "Wi-Fi 输入已恢复，已自动切回 Wi-Fi 音频"
                    return
                }
                if (!timedOut && nativeError.first == 0) clearDisplayedWifiError()
            }
            routeHandler.postDelayed(this, 100)
        }
    }
    private fun scheduleRouteRefresh() {
        routeHandler.removeCallbacks(routeRefresh)
        routeHandler.postDelayed(routeRefresh, 250)
    }
    fun updateRouting(input: InputSource, output: OutputSource, pair: Int) {
        val changed = inputSource != input || outputSource != output || inputPair != pair
        inputSource = input
        outputSource = output
        inputPair = pair
        if (input != InputSource.WIFI) wifiFallbackActive = false
        if (changed && isRunning) {
            routeNotice = "正在应用新的音频路由"
            routeHandler.removeCallbacks(routeRestart)
            routeHandler.post(routeRestart)
        }
    }
    /** Restart only AAudio/DSP streams; keep the native recording files open. */
    private fun restartStreamsForRouteChange() {
        if (!isRunning) return
        routeHandler.removeCallbacks(deviceRecovery)
        deviceSwitchInProgress = true
        routeHandler.removeCallbacks(bluetoothRouteMonitor)
        NativeAudio.stopForRouteChange()
        clearBluetoothRoute()
        activeInputDeviceId = -1
        activeOutputDeviceId = -1
        isRunning = false
        start()
        if (isRunning) {
            deviceSwitchInProgress = false
            return
        }

        val failedInputKey = systemInputDeviceKey
        val failedOutputKey = systemOutputDeviceKey
        val failedUsbInputKey = usbInputDeviceKey
        val failedUsbOutputKey = usbOutputDeviceKey
        val selectionChanged = failedInputKey != lastWorkingSystemInputDeviceKey ||
            failedOutputKey != lastWorkingSystemOutputDeviceKey ||
            failedUsbInputKey != lastWorkingUsbInputDeviceKey || failedUsbOutputKey != lastWorkingUsbOutputDeviceKey
        if (selectionChanged) {
            systemInputDeviceKey = lastWorkingSystemInputDeviceKey
            systemOutputDeviceKey = lastWorkingSystemOutputDeviceKey
            usbInputDeviceKey = lastWorkingUsbInputDeviceKey
            usbOutputDeviceKey = lastWorkingUsbOutputDeviceKey
            routeNotice = "设备切换失败，正在恢复之前的设备"
            // Some Android audio HALs return AAUDIO_ERROR_INTERNAL when a
            // device is reopened immediately after a failed route switch.
            routeHandler.postDelayed(deviceRecovery, DEVICE_RECOVERY_DELAY_MS)
        } else {
            deviceSwitchInProgress = false
            routeNotice = lastError ?: "音频设备重新连接失败"
        }
    }
    fun availableInputPairs(): List<ChannelPair> {
        if (!NativeAudio.available) return listOf(ChannelPair(0, "AAudio unavailable"))
        // The current USB Host stream opens one stereo pair. Do not expose
        // channel pairs that the native bridge cannot route yet.
        val count = 2
        return if (count < 2) listOf(ChannelPair(0, "Mono")) else (0 until count / 2).map { ChannelPair(it, "CH ${it * 2 + 1}/${it * 2 + 2}") }
    }
    fun start() {
        if (isRunning) return
        lastError = null
        usbOutputHostActive = false
        if (!NativeAudio.available) { lastError = "AAudio requires Android 8.0 or newer"; return }
        if (inputSource == InputSource.TEST_TONE && outputSource == OutputSource.NONE) {
            outputSource = OutputSource.SPEAKER
            lastError = "测试 Tone 需要本地输出，已切换到扬声器"
        }
        val pairs = availableInputPairs()
        val channels = if (inputSource == InputSource.USB) (pairs.size * 2).coerceIn(2, 8) else 1
        pushNativeParameters()
        val nativeInputChannels = if (inputSource == InputSource.WIFI) 2 else channels
        val inputDeviceId = if (inputSource == InputSource.BUILT_IN) resolveSystemInputDevice()?.id ?: -1 else -1
        val outputDeviceId = when (outputSource) {
            OutputSource.SPEAKER -> resolveSystemOutputDevice()?.id ?: -1
            OutputSource.BLUETOOTH -> prepareBluetoothRoute()
            else -> -1
        }
        val (usbInputDevice, usbOutputDevice) = selectedUsbAudioDevices()
        observedUsbInputDeviceName = usbInputDevice?.deviceName
        observedUsbOutputDeviceName = usbOutputDevice?.deviceName
        if ((inputSource == InputSource.USB && usbInputDevice == null) ||
            (outputSource == OutputSource.USB && usbOutputDevice == null))
            lastError = "所选 USB 输入或输出设备未连接，缺失的一侧暂回退到系统音频；设备恢复后会自动切回"
        if (inputSource == InputSource.BUILT_IN && systemInputDeviceKey != SYSTEM_DEVICE_DEFAULT && inputDeviceId < 0)
            lastError = "所选系统输入设备未连接，暂使用系统默认输入"
        if (outputSource == OutputSource.SPEAKER && systemOutputDeviceKey != SYSTEM_DEVICE_DEFAULT && outputDeviceId < 0)
            lastError = "所选系统输出设备未连接，暂使用系统默认输出"
        if (outputSource == OutputSource.BLUETOOTH && outputDeviceId < 0) lastError = "未检测到蓝牙耳机，暂使用默认输出"
        val useNetworkInput = inputSource == InputSource.WIFI && networkRole == 2 && !wifiFallbackActive
        val requestedUsbInputHost = inputSource == InputSource.USB
        val requestedUsbOutputHost = outputSource == OutputSource.USB
        usbConnections.close()
        val usbInputFd = openUsbHostConnection(usbInputDevice)
        val usbOutputFd = openUsbHostConnection(usbOutputDevice)
        if ((usbInputDevice != null && usbInputFd < 0) || (usbOutputDevice != null && usbOutputFd < 0)) {
            usbConnections.close()
            clearBluetoothRoute()
            lastError = "无法打开所选 USB 输入或输出设备，请检查设备授权和连接"
            return
        }
        var usbInputHost = requestedUsbInputHost && usbInputFd >= 0
        var usbOutputHost = requestedUsbOutputHost && usbOutputFd >= 0
        val enableOutput = outputSource != OutputSource.NONE
        val inputPreset = if (inputSource == InputSource.BUILT_IN) builtInMicSource.preset else 0
        var started = NativeAudio.start(sampleRate, outputSampleRate, bufferFrames, inputDeviceId, outputDeviceId, enableOutput, nativeInputChannels, inputPair, useNetworkInput, usbInputFd, usbOutputFd, usbInputHost, usbOutputHost, usbInputBitDepth, usbOutputBitDepth, usbInputBurstPackets, usbOutputBurstPackets, inputPreset)
        if (!started && (usbInputFd >= 0 || usbOutputFd >= 0)) {
            usbConnections.close()
            if (usbInputFd >= 0 && usbOutputFd >= 0 && usbInputFd != usbOutputFd) {
                clearBluetoothRoute()
                lastError = "无法启动所选的两个 USB 音频设备，请检查输入/输出能力及音频格式"
                return
            }
            usbInputHost = false
            usbOutputHost = false
            lastError = "USB Host 格式不可用，正在回退到系统 USB 音频"
            started = NativeAudio.start(sampleRate, outputSampleRate, bufferFrames, inputDeviceId, outputDeviceId, enableOutput, nativeInputChannels, inputPair, useNetworkInput, -1, -1, false, false, usbInputBitDepth, usbOutputBitDepth, usbInputBurstPackets, usbOutputBurstPackets, inputPreset)
        }
        if (!started && inputSource == InputSource.USB && nativeInputChannels == 2) {
            // Keep USB usable on devices whose driver rejects a stereo AAudio request.
            started = NativeAudio.start(sampleRate, outputSampleRate, bufferFrames, inputDeviceId, outputDeviceId, enableOutput, 1, inputPair, useNetworkInput, -1, -1, false, false, usbInputBitDepth, usbOutputBitDepth, usbInputBurstPackets, usbOutputBurstPackets, inputPreset)
            if (started) lastError = "USB 输入驱动拒绝立体声，已回退为单声道"
        }
        if (started) {
            isRunning = true
            applyWifiLowLatencyLock()
        }
        else { clearBluetoothRoute(); lastError = "AAudio stream open failed; check microphone and speaker settings" }
        if (isRunning) {
            lastWorkingSystemInputDeviceKey = systemInputDeviceKey
            lastWorkingSystemOutputDeviceKey = systemOutputDeviceKey
            lastWorkingUsbInputDeviceKey = usbInputDeviceKey
            lastWorkingUsbOutputDeviceKey = usbOutputDeviceKey
            activeInputDeviceId = if (usbInputHost) -3 else inputDeviceId
            activeOutputDeviceId = if (usbOutputHost) -4 else outputDeviceId
            usbOutputHostActive = NativeAudio.routeInfo().getOrElse(1) { -1 } == -4
            refreshRouteNotice()
            if (usbOutputHostActive) setOutputVolumePercent(outputVolumePercent)
            routeHandler.removeCallbacks(wifiHealthMonitor)
            routeHandler.postDelayed(wifiHealthMonitor, 100)
            routeHandler.removeCallbacks(bluetoothRouteMonitor)
            if (outputSource == OutputSource.BLUETOOTH) routeHandler.postDelayed(bluetoothRouteMonitor, BLUETOOTH_MONITOR_INTERVAL_MS)
        }
    }
    private fun refreshRouteNotice() {
        if (!isRunning) return
        val actual = NativeAudio.routeInfo()
        val actualInput = actual.getOrElse(0) { -1 }
        val actualOutput = actual.getOrElse(1) { -1 }
        val actualInputChannels = actual.getOrElse(2) { -1 }
        val (usbInputDevice, usbOutputDevice) = selectedUsbAudioDevices()
        val selectedUsbInputPresent = usbInputDevice != null
        val selectedUsbOutputPresent = usbOutputDevice != null
        val systemInputId = if (inputSource == InputSource.BUILT_IN) resolveSystemInputDevice()?.id ?: -1 else -1
        val systemOutputId = if (outputSource == OutputSource.SPEAKER) resolveSystemOutputDevice()?.id ?: -1 else -1
        val bluetoothOutputId = if (outputSource == OutputSource.BLUETOOTH) bluetoothOutputDevice()?.id ?: -1 else -1
        val warnings = mutableListOf<String>()
        val wifiError = displayedWifiErrorNotice
        if (!wifiError.isNullOrBlank()) warnings += wifiError
        if (wifiError.isNullOrBlank() && inputSource == InputSource.WIFI && !wifiFallbackActive && (networkRole != 2 || actualInput != -2)) warnings += "Wi-Fi 输入未生效，当前使用默认麦克风"
        if (wifiError.isNullOrBlank() && inputSource == InputSource.WIFI && wifiFallbackActive) warnings += "Wi-Fi 输入暂无数据，当前使用默认麦克风并等待恢复"
        if (inputSource == InputSource.BUILT_IN && systemInputDeviceKey != SYSTEM_DEVICE_DEFAULT && systemInputId < 0) warnings += "所选输入设备未连接，当前使用系统默认输入"
        else if (inputSource == InputSource.BUILT_IN && systemInputId >= 0 && actualInput != systemInputId) warnings += "所选输入设备未生效（实际设备 ID=$actualInput）"
        if (inputSource == InputSource.USB && !selectedUsbInputPresent) warnings += "所选 USB 输入设备已断开，当前使用系统默认输入；重新插入后将自动切回"
        else if (inputSource == InputSource.USB && actualInput != -3) warnings += "USB Host 输入未生效，当前使用系统默认输入"
        else if (inputSource == InputSource.USB && actualInputChannels < 2) warnings += "USB 输入已连接但当前仅为单声道（实际通道数=$actualInputChannels）"
        if (outputSource == OutputSource.SPEAKER && systemOutputDeviceKey != SYSTEM_DEVICE_DEFAULT && systemOutputId < 0) warnings += "所选输出设备未连接，当前使用系统默认输出"
        else if (outputSource == OutputSource.SPEAKER && systemOutputId >= 0 && actualOutput != systemOutputId) warnings += "所选输出设备未生效（实际设备 ID=$actualOutput）"
        if (outputSource == OutputSource.USB && !selectedUsbOutputPresent) warnings += "所选 USB 输出设备已断开，当前使用系统默认输出；重新插入后将自动切回"
        else if (outputSource == OutputSource.USB && actualOutput != -4) warnings += "USB Host 输出未生效，当前使用系统默认输出"
        if (outputSource == OutputSource.BLUETOOTH && bluetoothOutputId < 0) warnings += "蓝牙输出已断开，当前使用系统默认输出；设备恢复后将自动重连"
        else if (outputSource == OutputSource.BLUETOOTH && actualOutput != bluetoothOutputId) warnings += "蓝牙输出未生效，正在自动重连"
        routeNotice = warnings.takeIf { it.isNotEmpty() }?.joinToString("；")
    }
    fun setRecording(enabled: Boolean, dryBits: Int = 16, wetBits: Int = 16): Pair<File, File>? {
        if (!enabled) {
            routeHandler.removeCallbacks(recordingHealthMonitor)
            if (isRecording) NativeAudio.stopRecording()
            isRecording = false
            finishRecording()
            when (NativeAudio.recordingError()) {
                1 -> lastError = "录音队列已满，录音已停止；已保存的数据不会被清空，请检查存储写入速度"
                2 -> lastError = "录音文件写入失败，录音已停止，请检查存储空间"
                3 -> lastError = "录音已达到 WAV 文件大小上限，录音已停止"
            }
            return null
        }
        if (isRecording || !isRunning) return null
        val dryBitDepth = dryBits.takeIf { it == 16 || it == 24 || it == 32 } ?: 16
        val wetBitDepth = wetBits.takeIf { it == 16 || it == 24 || it == 32 } ?: 16
        val stamp = System.currentTimeMillis()
        if (Build.VERSION.SDK_INT >= 29) {
            val resolver = context.contentResolver
            try {
                val dryUri = resolver.insert(MediaStore.Audio.Media.EXTERNAL_CONTENT_URI, mediaValues("${stamp}_dry.wav")) ?: error("MediaStore insert failed")
                val wetUri = resolver.insert(MediaStore.Audio.Media.EXTERNAL_CONTENT_URI, mediaValues("${stamp}_wet.wav")) ?: error("MediaStore insert failed")
                val dryPfd = resolver.openFileDescriptor(dryUri, "w") ?: error("MediaStore open failed")
                val wetPfd = resolver.openFileDescriptor(wetUri, "w") ?: error("MediaStore open failed")
                val target = RecordingTarget(dryUri, wetUri, dryPfd, wetPfd)
                recordingTarget = target
                isRecording = NativeAudio.startRecordingFd(dryPfd.fd, wetPfd.fd, dryBitDepth, wetBitDepth)
                if (!isRecording) finishRecording(deletePending = true)
            } catch (_: Throwable) {
                recordingTarget?.let { resolver.delete(it.dryUri ?: return@let, null, null); resolver.delete(it.wetUri ?: return@let, null, null); it.dryPfd.close(); it.wetPfd.close() }
                recordingTarget = null
                lastError = "录音无法保存到系统录音目录"
            }
        } else {
            val folder = File(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_MUSIC), "Recordings/LiveAudioProcess").apply { mkdirs() }
            runCatching {
                val dry = File(folder, "${stamp}_dry.wav"); val wet = File(folder, "${stamp}_wet.wav")
                val dryPfd = ParcelFileDescriptor.open(dry, ParcelFileDescriptor.MODE_CREATE or ParcelFileDescriptor.MODE_TRUNCATE or ParcelFileDescriptor.MODE_WRITE_ONLY)
                val wetPfd = ParcelFileDescriptor.open(wet, ParcelFileDescriptor.MODE_CREATE or ParcelFileDescriptor.MODE_TRUNCATE or ParcelFileDescriptor.MODE_WRITE_ONLY)
                recordingTarget = RecordingTarget(null, null, dryPfd, wetPfd)
                isRecording = NativeAudio.startRecordingFd(dryPfd.fd, wetPfd.fd, dryBitDepth, wetBitDepth)
                if (!isRecording) finishRecording()
            }.onFailure { lastError = "录音无法保存到系统录音目录" }
        }
        if (isRecording) {
            routeHandler.removeCallbacks(recordingHealthMonitor)
            routeHandler.postDelayed(recordingHealthMonitor, 250)
        } else {
            lastError = "无法启动录音，请检查存储空间和文件访问权限"
        }
        return null
    }
    private fun mediaValues(name: String) = ContentValues().apply {
        put(MediaStore.Audio.Media.DISPLAY_NAME, name)
        put(MediaStore.Audio.Media.MIME_TYPE, "audio/wav")
        put(MediaStore.Audio.Media.RELATIVE_PATH, Environment.DIRECTORY_RECORDINGS + "/LiveAudioProcess")
        put(MediaStore.Audio.Media.IS_PENDING, 1)
    }
    private fun finishRecording(deletePending: Boolean = false) {
        val target = recordingTarget ?: return
        target.dryPfd.close(); target.wetPfd.close()
        if (Build.VERSION.SDK_INT >= 29 && !deletePending) {
            target.dryUri?.let { context.contentResolver.update(it, ContentValues().apply { put(MediaStore.Audio.Media.IS_PENDING, 0) }, null, null) }
            target.wetUri?.let { context.contentResolver.update(it, ContentValues().apply { put(MediaStore.Audio.Media.IS_PENDING, 0) }, null, null) }
        } else if (deletePending && Build.VERSION.SDK_INT >= 29) {
            target.dryUri?.let { context.contentResolver.delete(it, null, null) }
            target.wetUri?.let { context.contentResolver.delete(it, null, null) }
        }
        recordingTarget = null
    }
    fun stop() { if (isRecording) setRecording(false); routeHandler.removeCallbacks(routeRestart); routeHandler.removeCallbacks(routeRefresh); routeHandler.removeCallbacks(deviceRecovery); routeHandler.removeCallbacks(wifiHealthMonitor); routeHandler.removeCallbacks(bluetoothRouteMonitor); NativeAudio.stop(); releaseWifiLowLatencyLock(); usbConnections.close(); clearBluetoothRoute(); activeInputDeviceId = -1; activeOutputDeviceId = -1; usbOutputHostActive = false; deviceSwitchInProgress = false; observedUsbInputDeviceName = null; observedUsbOutputDeviceName = null; observedBluetoothDeviceId = Int.MIN_VALUE; bluetoothRetryCount = 0; nextBluetoothRetryAtMs = 0L; isRecording = false; isRunning = false }
    fun applyEffects(settings: EffectSettings) {
        dspEnabled = settings.dspEnabled
        eqEnabled = settings.eqEnabled
        reverbEnabled = settings.reverbEnabled
        limiterEnabled = settings.limiterEnabled
        loudnessEnabled = settings.loudnessEnabled
        eqBands = settings.eqBands
        exciterEnabled = settings.exciterEnabled
        exciterSettings = settings.exciter.normalized()
        dynamicsEnabled = settings.dynamicsEnabled
        dynamicsSettings = settings.dynamics.normalized()
        reverbRoom = settings.reverbRoom
        reverbDecay = settings.reverbDecay
        reverbDamping = settings.reverbDamping
        reverbMix = settings.reverbMix / 100f
        limiterInputGain = settings.limiterInputGain
        limiterThreshold = settings.limiterThreshold
        limiterRelease = settings.limiterRelease
        limiterCeiling = settings.limiterCeiling
        limiterLookAhead = settings.limiterLookAhead
        limiterAdaptiveRelease = settings.limiterAdaptiveRelease
        loudnessTarget = settings.loudnessTarget
        loudnessLra = settings.loudnessLra
        loudnessTruePeak = settings.loudnessTruePeak
        loudnessBoostOnly = settings.loudnessBoostOnly
        loudnessLookAhead = settings.loudnessLookAhead
        loudnessUpdateIntervalMs = settings.loudnessUpdateIntervalMs
        peakNormalizationEnabled = settings.peakNormalizationEnabled
        peakNormalizationSettings = settings.peakNormalization.normalized()
    }
    fun refreshNativeParameters() { pushNativeParameters() }
    suspend fun loadWav(uri: Uri) = withContext(Dispatchers.IO) {
        check(NativeAudio.available) { "当前设备不支持 Native 音频引擎" }
        val resolver = context.contentResolver
        val name = resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
            if (cursor.moveToFirst()) cursor.getString(0) else null
        } ?: "WAV 文件"
        val temporary = File.createTempFile("test-wav-", ".wav", context.cacheDir)
        try {
            resolver.openInputStream(uri)?.use { source ->
                temporary.outputStream().use { target ->
                    val buffer = ByteArray(64 * 1024)
                    while (true) {
                        coroutineContext.ensureActive()
                        val count = source.read(buffer)
                        if (count < 0) break
                        target.write(buffer, 0, count)
                    }
                }
            } ?: error("无法读取所选文件")
            coroutineContext.ensureActive()
            ParcelFileDescriptor.open(temporary, ParcelFileDescriptor.MODE_READ_ONLY).use { descriptor ->
                val result = NativeAudio.loadWav(descriptor.fd)
                check(result == 0) {
                    when (result) {
                        2 -> "文件不是有效的 RIFF WAV，或没有音频数据"
                        3 -> "暂支持单/双声道、8～384 kHz、8/16/24/32-bit PCM 或 32-bit Float WAV"
                        4 -> "无法分配 WAV 播放缓冲"
                        5 -> "无法启动 WAV 读取线程"
                        6 -> "WAV 文件不完整或已损坏"
                        else -> "读取 WAV 文件失败"
                    }
                }
            }
            wavFileName = name
        } finally {
            temporary.delete()
        }
    }

    fun wavPlaybackState(): WavPlaybackState = if (NativeAudio.available)
        WavPlaybackState.fromNative(wavFileName, NativeAudio.wavState()) else WavPlaybackState()

    fun playWav(playing: Boolean) {
        if (NativeAudio.available) NativeAudio.playWav(playing)
    }

    fun stopWav() {
        if (NativeAudio.available) NativeAudio.stopWav()
    }

    suspend fun releaseWav() = withContext(Dispatchers.IO) {
        if (NativeAudio.available) NativeAudio.releaseWav()
        wavFileName = ""
    }

    fun seekWav(milliseconds: Long) {
        if (NativeAudio.available) NativeAudio.seekWav(milliseconds.coerceAtLeast(0))
    }

    fun configureTone(enabled: Boolean) {
        if (NativeAudio.available) NativeAudio.configureTone(enabled, toneWaveform, toneMusic, toneChannels, toneFrequency, toneFrequency2, toneDurationSeconds, toneClickIntervalMs, toneLevel)
    }
    private fun pushNativeParameters() {
        if (!NativeAudio.available) return
        val flags = (if (dspEnabled) 1 else 0) or
            (if (eqEnabled) 2 else 0) or
            (if (reverbEnabled) 4 else 0) or
            (if (limiterEnabled) 8 else 0) or
            (if (loudnessEnabled) 16 else 0) or
            (if (exciterEnabled) 32 else 0) or
            (if (peakNormalizationEnabled) 64 else 0)
        val bands = eqBands
        val dynamics = dynamicsEnabled to dynamicsSettings
        if (configuredDynamics != dynamics) {
            NativeAudio.configureDynamics(dynamics.first, dynamics.second.nativeValues())
            configuredDynamics = dynamics
        }
        NativeAudio.update(flags, floatArrayOf(
            reverbRoom, reverbDecay, reverbDamping, reverbMix * 100f,
            limiterInputGain, limiterThreshold, limiterRelease, limiterCeiling,
            limiterLookAhead, if (limiterAdaptiveRelease) 1f else 0f,
            loudnessTarget, loudnessLra, loudnessTruePeak,
            if (loudnessBoostOnly) 1f else 0f, loudnessLookAhead,
            loudnessUpdateIntervalMs
        ) + exciterSettings.nativeValues() + peakNormalizationSettings.nativeValues() + eqNativeValues(bands))
        NativeAudio.configureTone(inputSource == InputSource.TEST_TONE, toneWaveform, toneMusic, toneChannels, toneFrequency, toneFrequency2, toneDurationSeconds, toneClickIntervalMs, toneLevel)
    }

    companion object {
        private fun formatSampleRate(rate: Int) = if (rate % 1_000 == 0) "${rate / 1_000} kHz" else "${rate / 1000f} kHz"
        private const val BLUETOOTH_MONITOR_INTERVAL_MS = 1_000L
        private const val BLUETOOTH_ROUTE_RETRY_BASE_MS = 500L
        private const val BLUETOOTH_ROUTE_RETRY_MAX_MS = 8_000L
        private const val BLUETOOTH_ROUTE_RETRY_LIMIT = 6
        private const val DEVICE_RECOVERY_DELAY_MS = 500L
    }
}

enum class InputSource(val label: String) { BUILT_IN("内置麦克风"), USB("USB 声卡 / AD2R"), WIFI("Wi-Fi 音频"), TEST_TONE("测试 Tone") }
enum class OutputSource(val label: String) { NONE("不输出"), SPEAKER("扬声器 / 有线"), USB("USB 声卡 / AD2R"), BLUETOOTH("蓝牙耳机"), WIFI("Wi-Fi 音频") }
data class ChannelPair(val index: Int, val label: String)
