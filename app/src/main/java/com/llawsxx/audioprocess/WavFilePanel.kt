package com.llawsxx.audioprocess

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.material3.Button
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

@Composable
fun WavFilePanel(
    state: WavPlaybackState,
    running: Boolean,
    loading: Boolean,
    error: String?,
    onChoose: () -> Unit,
    onPlay: (Boolean) -> Unit,
    onStop: () -> Unit,
    onRelease: () -> Unit,
    onSeek: (Long) -> Unit
) {
    var dragPosition by remember(state.name, state.durationMs) { mutableStateOf<Float?>(null) }
    val progress = if (state.durationMs > 0) state.positionMs.toFloat() / state.durationMs else 0f
    val displayedPosition = dragPosition?.let { (it * state.durationMs).toLong() } ?: state.positionMs
    val muted = Color(0xFF8EA0A8)
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        OutlinedButton(onClick = onChoose, enabled = !loading) {
            Text(if (state.loaded) "更换 WAV 文件" else "选择 WAV 文件")
        }
        Text("直接读取所选文件，不创建副本。", color = muted, fontSize = 11.sp)
        if (loading) {
            LinearProgressIndicator(Modifier.fillMaxWidth())
            Text("正在处理文件…", color = muted, fontSize = 12.sp)
        }
        if (error != null) Text(error, color = MaterialTheme.colorScheme.error, fontSize = 12.sp)
        if (state.loaded) {
            Text(state.name, color = Color.White, fontSize = 13.sp)
            Text(
                "${state.sampleRate} Hz · ${if (state.channels == 1) "单声道" else "立体声"} · ${state.bits}-bit ${if (state.floatingPoint) "Float" else "PCM"}",
                color = muted, fontSize = 12.sp
            )
            Slider(
                value = (dragPosition ?: progress).coerceIn(0f, 1f),
                onValueChange = { dragPosition = it },
                onValueChangeFinished = {
                    dragPosition?.let { onSeek((it * state.durationMs).toLong()) }
                    dragPosition = null
                },
                enabled = !loading && state.durationMs > 0,
                modifier = Modifier.fillMaxWidth().semantics { contentDescription = "WAV 播放进度" }
            )
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Text(wavTimeLabel(displayedPosition), color = Color.White, fontSize = 12.sp)
                Text(wavTimeLabel(state.durationMs), color = muted, fontSize = 12.sp)
            }
            Button(onClick = { onPlay(!state.playing) }, enabled = running && !loading && !state.error) {
                Text(if (!running) "启动引擎后播放" else if (state.playing) "暂停" else if (state.positionMs >= state.durationMs) "重新播放" else "播放")
            }
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton(onClick = onStop, enabled = !loading) { Text("停止") }
                OutlinedButton(onClick = onRelease, enabled = !loading) { Text("释放文件") }
            }
            Text("停止后进度归零；释放文件会关闭读取线程并释放文件与播放缓冲。", color = muted, fontSize = 11.sp)
            if (state.error) Text("文件定位或读取失败，请重新选择 WAV 文件。", color = MaterialTheme.colorScheme.error, fontSize = 12.sp)
            Text("拖动进度条跳转；文件音频经过当前 DSP 处理链，电平与声道选择同样生效。", color = muted, fontSize = 11.sp)
        } else {
            Text("支持单/双声道 PCM 8/16/24/32-bit、Float32 WAV；按引擎采样率播放。", color = muted, fontSize = 11.sp)
        }
    }
}
