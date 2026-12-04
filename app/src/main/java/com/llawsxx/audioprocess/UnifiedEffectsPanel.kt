package com.llawsxx.audioprocess

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

private val UnifiedPanel = Color(0xFF182126)
private val UnifiedMuted = Color(0xFF8EA0A8)
private val UnifiedTeal = Color(0xFF43D5C1)

@Composable
fun UnifiedEffectsPanel(settings: EffectSettings, onChange: (EffectSettings) -> Unit) {
    Card(
        colors = CardDefaults.cardColors(containerColor = UnifiedPanel),
        shape = RoundedCornerShape(8.dp),
        modifier = Modifier.fillMaxWidth()
    ) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(7.dp)) {
            Text("处理链参数", color = Color.White, fontWeight = FontWeight.Bold)

            GroupTitle("卷积混响 Convolution Reverb")
            ParameterSlider("Room size", settings.reverbRoom, 0f..100f, { onChange(settings.copy(reverbRoom = it)) }, "${settings.reverbRoom.toInt()}%")
            ParameterSlider("Decay", settings.reverbDecay, .2f..6f, { onChange(settings.copy(reverbDecay = it)) }, "${"%.1f".format(settings.reverbDecay)} s")
            ParameterSlider("Damping", settings.reverbDamping, 0f..100f, { onChange(settings.copy(reverbDamping = it)) }, "${settings.reverbDamping.toInt()}%")
            ParameterSlider("Dry / Wet", settings.reverbMix, 0f..100f, { onChange(settings.copy(reverbMix = it)) }, "${settings.reverbMix.toInt()}%")

            DynamicsPanel(settings, onChange)

            GroupTitle("响度标准化 Loudness · Limiter 前级")
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text("仅提升音量", color = Color.White, fontSize = 11.sp)
                    Text("不衰减原始信号，真峰值仅限制新增增益", color = UnifiedMuted, fontSize = 10.sp)
                }
                Switch(
                    checked = settings.loudnessBoostOnly,
                    onCheckedChange = { onChange(settings.copy(loudnessBoostOnly = it)) }
                )
            }
            ParameterSlider("目标响度", settings.loudnessTarget, -30f..-5f, { onChange(settings.copy(loudnessTarget = it)) }, "${"%.1f".format(settings.loudnessTarget)} LUFS")
            ParameterSlider("响度范围 LRA", settings.loudnessLra, 1f..20f, { onChange(settings.copy(loudnessLra = it)) }, "${"%.1f".format(settings.loudnessLra)} LU")
            UpdateIntervalSlider(settings.loudnessUpdateIntervalMs) {
                onChange(settings.copy(loudnessUpdateIntervalMs = it))
            }
            ParameterSlider("真峰值上限", settings.loudnessTruePeak, -9f..0f, { onChange(settings.copy(loudnessTruePeak = it)) }, "${"%.1f".format(settings.loudnessTruePeak)} dBTP")
            LookAheadSlider("前视时间", settings.loudnessLookAhead, 5f..50f) {
                onChange(settings.copy(loudnessLookAhead = it))
            }

            GroupTitle("峰值标准化 Peak Normalize")
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text("启用峰值标准化", color = Color.White, fontSize = 11.sp)
                    Text("跟随最近 1 秒的立体声采样峰值，不使用 LUFS / LRA 统计", color = UnifiedMuted, fontSize = 10.sp)
                }
                Switch(checked = settings.peakNormalizationEnabled, onCheckedChange = { onChange(settings.copy(peakNormalizationEnabled = it)) })
            }
            if (settings.peakNormalizationEnabled && settings.loudnessEnabled) {
                Text("与响度标准化串联处理；若只按峰值调整，请关闭响度标准化。", color = UnifiedTeal, fontSize = 10.sp)
            }
            val peak = settings.peakNormalization
            ParameterSlider("目标峰值", peak.target, -30f..0f, { onChange(settings.copy(peakNormalization = peak.copy(target = it))) }, "${"%.1f".format(peak.target)} dBFS")
            ParameterSlider("保护上限", peak.ceiling, -9f..0f, { onChange(settings.copy(peakNormalization = peak.copy(ceiling = it))) }, "${"%.1f".format(peak.ceiling)} dBFS")
            ParameterSlider("最大提升", peak.maxBoost, 0f..60f, { onChange(settings.copy(peakNormalization = peak.copy(maxBoost = it))) }, "${"%.1f".format(peak.maxBoost)} dB")
            Text("目标高于保护上限时以上限为准；低于 −60 dBFS 暂停提升。高增益会放大底噪。", color = UnifiedMuted, fontSize = 10.sp)
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text("仅提升音量", color = Color.White, fontSize = 11.sp)
                    Text("不衰减原始输入；原始超限峰值不会被压低", color = UnifiedMuted, fontSize = 10.sp)
                }
                Switch(checked = peak.boostOnly, onCheckedChange = { onChange(settings.copy(peakNormalization = peak.copy(boostOnly = it))) })
            }
            UpdateIntervalSlider(peak.updateIntervalMs) {
                onChange(settings.copy(peakNormalization = peak.copy(updateIntervalMs = it)))
            }
            ParameterSlider("提升时间", peak.gainIncreaseMs, 1f..30000f, {
                onChange(settings.copy(peakNormalization = peak.copy(gainIncreaseMs = it)))
            }, releaseLabel(peak.gainIncreaseMs))
            ParameterSlider("降低时间", peak.gainDecreaseMs, 1f..30000f, {
                onChange(settings.copy(peakNormalization = peak.copy(gainDecreaseMs = it)))
            }, releaseLabel(peak.gainDecreaseMs))
            Text("控制标准化增益的提升 / 降低速度，时间越短调整越快；约一个时间常数完成 63% 的线性增益变化。峰值保护独立工作。", color = UnifiedMuted, fontSize = 10.sp)
            LookAheadSlider("前视时间", peak.lookAhead, 5f..50f) {
                onChange(settings.copy(peakNormalization = peak.copy(lookAhead = it)))
            }

            GroupTitle("限制器 Limiter")
            ParameterSlider("Input Gain", settings.limiterInputGain, -24f..24f, { onChange(settings.copy(limiterInputGain = it)) }, limiterDbLabel(settings.limiterInputGain))
            ParameterSlider("Threshold", settings.limiterThreshold, -24f..0f, { onChange(settings.copy(limiterThreshold = it)) }, limiterDbLabel(settings.limiterThreshold))
            ParameterSlider("Release", settings.limiterRelease, 10f..10000f, { onChange(settings.copy(limiterRelease = it)) }, releaseLabel(settings.limiterRelease))
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text("自适应释放", color = Color.White, fontSize = 11.sp)
                    Text("短峰值快速恢复，持续峰值平滑恢复", color = UnifiedMuted, fontSize = 10.sp)
                }
                Switch(
                    checked = settings.limiterAdaptiveRelease,
                    onCheckedChange = { onChange(settings.copy(limiterAdaptiveRelease = it)) }
                )
            }
            ParameterSlider("Ceiling", settings.limiterCeiling, -6f..0f, { onChange(settings.copy(limiterCeiling = it)) }, limiterDbLabel(settings.limiterCeiling))
            LookAheadSlider("Look-ahead", settings.limiterLookAhead, 0f..50f) {
                onChange(settings.copy(limiterLookAhead = it))
            }

        }
    }
}

@Composable
private fun GroupTitle(text: String) {
    Text(text, color = UnifiedTeal, fontSize = 11.sp, fontWeight = FontWeight.Bold, modifier = Modifier.padding(top = 5.dp))
}

@Composable
private fun LookAheadSlider(label: String, value: Float, range: ClosedFloatingPointRange<Float>, onChange: (Float) -> Unit) {
    var pending by remember(value) { mutableFloatStateOf(value) }
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text(label, color = Color.White, fontSize = 11.sp, modifier = Modifier.width(64.dp), maxLines = 1)
        Slider(
            value = pending,
            onValueChange = { pending = it },
            onValueChangeFinished = { onChange(pending) },
            valueRange = range,
            modifier = Modifier.weight(1f).height(30.dp)
        )
        Spacer(Modifier.width(8.dp))
        Text("${"%.1f".format(pending)} ms", color = UnifiedMuted, fontSize = 10.sp, modifier = Modifier.width(64.dp))
    }
}

@Composable
private fun UpdateIntervalSlider(value: Float, onChange: (Float) -> Unit) {
    var pending by remember(value) { mutableFloatStateOf(value) }
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text("更新间隔", color = Color.White, fontSize = 11.sp, modifier = Modifier.width(64.dp))
        Slider(
            value = pending,
            onValueChange = { pending = (((it / 100f) + 0.5f).toInt() * 100f).coerceIn(100f, 3000f) },
            onValueChangeFinished = { onChange(pending) },
            valueRange = 100f..3000f,
            steps = 28,
            modifier = Modifier.weight(1f).height(30.dp)
        )
        Spacer(Modifier.width(8.dp))
        Text("${pending.toInt()} ms", color = UnifiedMuted, fontSize = 10.sp, modifier = Modifier.width(64.dp))
    }
}

@Composable
private fun ParameterSlider(label: String, value: Float, range: ClosedFloatingPointRange<Float>, onChange: (Float) -> Unit, readout: String) {
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text(label, color = Color.White, fontSize = 11.sp, modifier = Modifier.width(64.dp), maxLines = 1)
        Slider(value = value, onValueChange = onChange, valueRange = range, modifier = Modifier.weight(1f).height(30.dp))
        Spacer(Modifier.width(8.dp))
        Text(readout, color = UnifiedMuted, fontSize = 10.sp, modifier = Modifier.width(64.dp), maxLines = 1)
    }
}

private fun releaseLabel(value: Float): String =
    if (value >= 1000f) "${"%.2f".format(value / 1000f)} s" else "${value.toInt()} ms"

private fun limiterDbLabel(value: Float): String = "%.2f dB".format(value)
