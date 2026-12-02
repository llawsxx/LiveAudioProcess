package com.llawsxx.audioprocess

import android.graphics.Paint
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.drag
import androidx.compose.foundation.gestures.waitForUpOrCancellation
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.abs
import kotlin.math.exp
import kotlin.math.ln

private val DynamicsMuted = Color(0xFF8EA0A8)
private val DynamicsAccent = Color(0xFF43D5C1)
private val DynamicsCompression = Color(0xFFFFB45C)
private val DynamicsExpansion = Color(0xFF78B8FF)

@Composable
fun DynamicsPanel(settings: EffectSettings, onChange: (EffectSettings) -> Unit) {
    val dynamics = settings.dynamics
    val curve = remember(dynamics) { dynamics.curve() }
    var selectedId by rememberSaveable { mutableIntStateOf(0) }
    val selected = curve.nodes.firstOrNull { it.id == selectedId } ?: dynamics.points.firstOrNull()
    val regions = remember(curve) { curve.regions() }
    fun update(value: DynamicsSettings) = onChange(settings.copy(dynamics = value))
    fun add(input: Float? = null, output: Float? = null) {
        val updated = dynamics.addPoint(input, output)
        val existing = dynamics.points.map { it.id }.toSet()
        updated.points.firstOrNull { it.id !in existing }?.let { selectedId = it.id }
        update(updated)
    }
    Column(Modifier.fillMaxWidth().padding(vertical = 10.dp), verticalArrangement = Arrangement.spacedBy(7.dp)) {
        HorizontalDivider(color = DynamicsMuted.copy(alpha = .25f))
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text("图形动态处理 Dynamics", color = DynamicsAccent, fontWeight = FontWeight.Bold, fontSize = 13.sp)
                Text("混响之后 → 输入 / 输出电平映射 → 响度标准化", color = DynamicsMuted, fontSize = 10.sp)
            }
            Switch(settings.dynamicsEnabled, { onChange(settings.copy(dynamicsEnabled = it)) })
        }
        Text(
            if (!settings.dspEnabled) "整体 DSP 已关闭，曲线为配置预览"
            else if (!settings.dynamicsEnabled) "动态处理已旁路，曲线为配置预览"
            else "立体声联动峰值检测 · 一条映射曲线处理音频",
            color = DynamicsMuted, fontSize = 11.sp
        )
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            FilterChip(!dynamics.smooth, onClick = { update(dynamics.copy(smooth = false)) }, label = { Text("直线", fontSize = 12.sp) })
            FilterChip(dynamics.smooth, onClick = { update(dynamics.copy(smooth = true)) }, label = { Text("平滑曲线", fontSize = 12.sp) })
        }
        DynamicsGraph(curve, selected?.id, { selectedId = it }, { input, output -> add(input, output) }) { id, input, output ->
            update(dynamics.withPoint(id, input, output))
        }
        Text("横轴：原始输入 dBFS · 纵轴：目标输出 dBFS（−96～0）", color = DynamicsMuted, fontSize = 10.sp)
        Text("双击空白处添加节点；左右拖动改原始电平，上下拖动改目标电平。端点横坐标固定、输出可调，节点不会相互越过。", color = DynamicsMuted, fontSize = 10.sp)
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedButton(onClick = { add() }, modifier = Modifier.weight(1f)) { Text("添加节点", fontSize = 12.sp) }
            OutlinedButton(enabled = selected != null && selected.id > 0, onClick = {
                selected?.let { point ->
                    val index = dynamics.points.indexOf(point)
                    val updated = dynamics.removePoint(point.id)
                    selectedId = updated.points.getOrNull(index.coerceAtMost(updated.points.lastIndex))?.id ?: 0
                    update(updated)
                }
            }, modifier = Modifier.weight(1f)) { Text("删除节点", fontSize = 12.sp) }
        }
        LazyRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                items(curve.nodes, key = { it.id }) { point ->
                    FilterChip(point.id == selected?.id, onClick = { selectedId = point.id }, label = {
                        Text("${dynamicsNodeLabel(point.id)} · ${"%.1f".format(point.input)} → ${"%.1f".format(point.output)}", fontSize = 11.sp)
                    })
                }
        }
        if (selected != null) {
            val index = curve.nodes.indexOfFirst { it.id == selected.id }
            val previous = curve.nodes.getOrNull(index - 1)
            val next = curve.nodes.getOrNull(index + 1)
            Text("${dynamicsNodeLabel(selected.id)}：${"%.1f".format(selected.input)} → ${"%.1f".format(selected.output)} dBFS · ${"%+.1f".format(selected.output - selected.input)} dB", color = Color.White, fontSize = 12.sp)
            val inputRange = if (selected.id < 0) selected.input..selected.input
                else previous!!.input + DYNAMICS_POINT_GAP..next!!.input - DYNAMICS_POINT_GAP
            DynamicsSlider("原始电平", selected.input, inputRange, "%.1f dB".format(selected.input)) {
                update(dynamics.withPoint(selected.id, it, selected.output))
            }
            DynamicsSlider("目标电平", selected.output, (previous?.output ?: -96f)..(next?.output ?: 0f), "%.1f dB".format(selected.output)) {
                update(dynamics.withPoint(selected.id, selected.input, it))
            }
        }
        Text("实际压缩 / 扩展区间", color = Color.White, fontSize = 12.sp, fontWeight = FontWeight.Bold)
        val activeRegions = regions.filter { it.type != DynamicsRegionType.CONSTANT_GAIN }
        if (activeRegions.isEmpty()) Text("当前没有压缩 / 扩展区间，曲线为等比例映射。", color = DynamicsMuted, fontSize = 11.sp)
        activeRegions.forEach { region ->
            val color = if (region.type == DynamicsRegionType.COMPRESSION) DynamicsCompression else DynamicsExpansion
            Column(Modifier.fillMaxWidth().clip(RoundedCornerShape(6.dp)).background(color.copy(alpha = .08f)).padding(10.dp)) {
                Text("${region.type.label} · ${dynamicsRatioLabel(region)}", color = color, fontSize = 12.sp, fontWeight = FontWeight.Bold)
                Text("输入 ${"%.1f".format(region.inputStart)} ～ ${"%.1f".format(region.inputEnd)} dBFS", color = Color.White, fontSize = 11.sp)
                Text("输出 ${"%.1f".format(region.outputStart)} ～ ${"%.1f".format(region.outputEnd)} dBFS", color = DynamicsMuted, fontSize = 11.sp)
            }
        }
        Text("区间与比例由实际曲线斜率自动计算，不是独立串联的处理器；平滑曲线显示局部比例范围。", color = DynamicsMuted, fontSize = 10.sp)
        DynamicsSlider("检测启动", dynamics.attack, .1f..200f, "%.1f ms".format(dynamics.attack), logarithmic = true) { update(dynamics.copy(attack = it)) }
        DynamicsSlider("检测释放", dynamics.release, 5f..2000f, "%.0f ms".format(dynamics.release), logarithmic = true) { update(dynamics.copy(release = it)) }
        Text("白线对应实际静态映射；瞬态跟随检测启动 / 释放，并平滑切换增益。输入高于 0 dBFS 不提供编辑点，也不会因此硬削波。", color = DynamicsMuted, fontSize = 10.sp)
        TextButton(onClick = { selectedId = 0; update(dynamics.copy(points = emptyList(), lowOutput = -96f, highOutput = 0f)) }) { Text("重置曲线为直通", fontSize = 11.sp) }
        HorizontalDivider(color = DynamicsMuted.copy(alpha = .25f))
    }
}

private fun dynamicsNodeLabel(id: Int) = when (id) { -1 -> "低端"; -2 -> "高端"; else -> "节点 #$id" }

private fun dynamicsRatioLabel(region: DynamicsRegion): String {
    fun number(value: Double) = if (!value.isFinite()) "∞" else "%.2f".format(value)
    val minimum = if (region.type == DynamicsRegionType.COMPRESSION) {
        if (region.maximumSlope < 1e-9) Double.POSITIVE_INFINITY else 1.0 / region.maximumSlope
    } else region.minimumSlope
    val maximum = if (region.type == DynamicsRegionType.COMPRESSION) {
        if (region.minimumSlope < 1e-9) Double.POSITIVE_INFINITY else 1.0 / region.minimumSlope
    } else region.maximumSlope
    val range = if (minimum == maximum || abs(maximum - minimum) < .001) number(minimum) else "${number(minimum)}～${number(maximum)}"
    return if (region.type == DynamicsRegionType.COMPRESSION) "$range:1" else "1:$range"
}

@Composable
private fun DynamicsSlider(label: String, value: Float, range: ClosedFloatingPointRange<Float>, readout: String,
    logarithmic: Boolean = false, onChange: (Float) -> Unit) {
    val enabled = range.endInclusive - range.start > .0001f
    val minimum = if (logarithmic) ln(range.start) else range.start
    val maximum = if (logarithmic) ln(range.endInclusive) else range.endInclusive
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text(label, color = Color.White, fontSize = 11.sp, modifier = Modifier.width(56.dp))
        Slider(value = if (!enabled) 0f else if (logarithmic) ln(value).coerceIn(minimum, maximum) else value.coerceIn(minimum, maximum),
            onValueChange = { onChange(if (logarithmic) exp(it) else it) }, enabled = enabled,
            valueRange = if (enabled) minimum..maximum else 0f..1f, modifier = Modifier.weight(1f).height(32.dp))
        Text(readout, color = DynamicsMuted, fontSize = 10.sp, modifier = Modifier.width(70.dp))
    }
}

private fun dynamicsBounds(width: Float, height: Float, density: Float) =
    Rect(34f * density, 20f * density, width - 12f * density, height - 26f * density)

private fun dynamicsPoint(input: Float, output: Float, bounds: Rect) =
    Offset(bounds.left + (input + 96f) / 96f * bounds.width, bounds.bottom - (output + 96f) / 96f * bounds.height)

@Composable
private fun DynamicsGraph(curve: DynamicsCurve, selectedId: Int?, onSelect: (Int) -> Unit,
    onAdd: (Float, Float) -> Unit, onMove: (Int, Float, Float) -> Unit) {
    val latestCurve by rememberUpdatedState(curve)
    val latestSelected by rememberUpdatedState(selectedId)
    val latestOnSelect by rememberUpdatedState(onSelect)
    val latestOnAdd by rememberUpdatedState(onAdd)
    val latestOnMove by rememberUpdatedState(onMove)
    val density = LocalDensity.current
    val labelPaint = remember(density) {
        Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = with(density) { 9.sp.toPx() }; color = android.graphics.Color.rgb(142, 160, 168) }
    }
    val nodePaint = remember(density) {
        Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = with(density) { 9.sp.toPx() }; textAlign = Paint.Align.CENTER; color = android.graphics.Color.WHITE }
    }
    Canvas(Modifier.fillMaxWidth().aspectRatio(1f).clip(RoundedCornerShape(8.dp)).background(Color(0xFF0C141A))
        .semantics { contentDescription = "动态处理输入输出映射曲线，负96至0 dBFS，双击添加节点，拖动节点修改原始和目标电平" }
        .pointerInput(Unit) {
            var previousTapTime = 0L
            var previousTapPosition = Offset.Zero
            awaitEachGesture {
                val down = awaitFirstDown(requireUnconsumed = false)
                val bounds = dynamicsBounds(size.width.toFloat(), size.height.toFloat(), density.density)
                val candidates = latestCurve.nodes.filter {
                    (dynamicsPoint(it.input, it.output, bounds) - down.position).getDistance() < 24.dp.toPx() }
                val hit = candidates.firstOrNull { it.id == latestSelected } ?: candidates.minByOrNull {
                    (dynamicsPoint(it.input, it.output, bounds) - down.position).getDistance()
                }
                if (hit != null) {
                    previousTapTime = 0L
                    latestOnSelect(hit.id)
                    val grab = down.position - dynamicsPoint(hit.input, hit.output, bounds)
                    down.consume()
                    drag(down.id) { change ->
                        val position = change.position - grab
                        val input = ((position.x - bounds.left) / bounds.width * 96f - 96f).coerceIn(-96f, 0f)
                        val output = ((bounds.bottom - position.y) / bounds.height * 96f - 96f).coerceIn(-96f, 0f)
                        latestOnMove(hit.id, input, output)
                        change.consume()
                    }
                } else if (bounds.contains(down.position)) {
                    val up = waitForUpOrCancellation()
                    if (up != null && up.uptimeMillis - down.uptimeMillis < viewConfiguration.longPressTimeoutMillis) {
                        val elapsed = down.uptimeMillis - previousTapTime
                        if (previousTapTime != 0L && elapsed in viewConfiguration.doubleTapMinTimeMillis..viewConfiguration.doubleTapTimeoutMillis &&
                            (down.position - previousTapPosition).getDistance() <= 24.dp.toPx()) {
                            latestOnAdd(((up.position.x - bounds.left) / bounds.width * 96f - 96f).coerceIn(-96f, 0f),
                                ((bounds.bottom - up.position.y) / bounds.height * 96f - 96f).coerceIn(-96f, 0f))
                            previousTapTime = 0L
                            up.consume()
                        } else { previousTapTime = up.uptimeMillis; previousTapPosition = up.position }
                    } else previousTapTime = 0L
                }
            }
        }) {
        val bounds = dynamicsBounds(size.width, size.height, density.density)
        val canvas = drawContext.canvas.nativeCanvas
        listOf(-96, -72, -48, -24, 0).forEach { level ->
            val position = dynamicsPoint(level.toFloat(), level.toFloat(), bounds)
            drawLine(DynamicsMuted.copy(alpha = .15f), Offset(position.x, bounds.top), Offset(position.x, bounds.bottom))
            drawLine(DynamicsMuted.copy(alpha = .15f), Offset(bounds.left, position.y), Offset(bounds.right, position.y))
            labelPaint.textAlign = Paint.Align.CENTER
            canvas.drawText(level.toString(), position.x, size.height - 7.dp.toPx(), labelPaint)
            labelPaint.textAlign = Paint.Align.RIGHT
            canvas.drawText(level.toString(), bounds.left - 5.dp.toPx(), position.y + 3.dp.toPx(), labelPaint)
        }
        labelPaint.textAlign = Paint.Align.LEFT
        canvas.drawText("输出 dBFS", bounds.left, 12.dp.toPx(), labelPaint)
        clipRect(bounds.left, bounds.top, bounds.right, bounds.bottom) {
            drawLine(DynamicsMuted.copy(alpha = .4f), bounds.bottomLeft, bounds.topRight,
                pathEffect = PathEffect.dashPathEffect(floatArrayOf(5.dp.toPx(), 4.dp.toPx())))
            val path = Path().apply {
                val start = dynamicsPoint(curve.nodes.first().input, curve.nodes.first().output, bounds)
                moveTo(start.x, start.y)
                curve.bezierControls.forEachIndexed { index, controls ->
                    val first = dynamicsPoint(controls[0], controls[1], bounds)
                    val second = dynamicsPoint(controls[2], controls[3], bounds)
                    val next = curve.nodes[index + 1]
                    val end = dynamicsPoint(next.input, next.output, bounds)
                    cubicTo(first.x, first.y, second.x, second.y, end.x, end.y)
                }
            }
            drawPath(path, Color.White, style = Stroke(2.dp.toPx()))
        }
        curve.nodes.forEachIndexed { index, node ->
            val point = dynamicsPoint(node.input, node.output, bounds)
                val color = if (node.id == selectedId) DynamicsAccent else Color(0xFF476070)
                drawCircle(Color(0xFF0C141A), 8.dp.toPx(), point)
                drawCircle(color, 8.dp.toPx(), point, style = Stroke(2.dp.toPx()))
                canvas.drawText(if (node.id == -1) "低" else if (node.id == -2) "高" else index.toString(), point.x, point.y + 3.dp.toPx(), nodePaint)
        }
    }
}
