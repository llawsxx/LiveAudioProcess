package com.llawsxx.audioprocess

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

@Composable
internal fun RecordingPanel(
    dryBits: Int,
    wetBits: Int,
    recording: Boolean,
    onDryBitDepthChange: (Int) -> Unit,
    onWetBitDepthChange: (Int) -> Unit
) {
    val muted = Color(0xFF8EA0A8)
    Card(
        colors = CardDefaults.cardColors(containerColor = Color(0xFF182126)),
        shape = RoundedCornerShape(8.dp),
        modifier = Modifier.fillMaxWidth()
    ) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text("录音格式", color = Color.White, fontWeight = FontWeight.Bold)
            RecordingFormatRow("DRY 干声", dryBits, recording, onDryBitDepthChange)
            RecordingFormatRow("WET 湿声", wetBits, recording, onWetBitDepthChange)
            Text("两路格式独立保存 · WAV · 立体声 · 与引擎相同采样率", color = muted, fontSize = 11.sp)
            Text("USB / 麦克风 DRY 独立采集入队，不受监听输入队列清空影响；WET 仍使用实时 DSP。", color = muted, fontSize = 11.sp)
            Text("录音期间不可更改格式；32-bit Float 保留超出 ±1 的数值，不会因写入文件额外削波，但不能恢复采集或 DSP 中已经发生的削波。", color = muted, fontSize = 10.sp)
        }
    }
}

@Composable
private fun RecordingFormatRow(label: String, bits: Int, recording: Boolean, onBitDepthChange: (Int) -> Unit) {
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text("$label · ${if (bits == 32) "Float32 浮点" else "${bits}-bit PCM 整数"}", color = Color.White, fontSize = 12.sp)
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            listOf(16, 24, 32).forEach { depth ->
                FilterChip(
                    selected = bits == depth,
                    enabled = !recording,
                    onClick = { onBitDepthChange(depth) },
                    label = { Text(if (depth == 32) "32-bit Float" else "${depth}-bit") }
                )
            }
        }
    }
}
