package com.llawsxx.audioprocess

import android.content.SharedPreferences
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sqrt

const val DYNAMICS_MIN_DB = -96f
const val DYNAMICS_POINT_GAP = .1f

data class DynamicsPointSettings(val id: Int, val input: Float, val output: Float)

data class DynamicsSettings(
    val points: List<DynamicsPointSettings> = emptyList(),
    val smooth: Boolean = false,
    val attack: Float = 10f,
    val release: Float = 120f,
    val lowOutput: Float = DYNAMICS_MIN_DB,
    val highOutput: Float = 0f
) {
    fun normalized(): DynamicsSettings {
        val identifiers = HashSet<Int>()
        val normalized = ArrayList<DynamicsPointSettings>()
        var previousInput = DYNAMICS_MIN_DB
        val minimumOutput = if (lowOutput.isFinite()) lowOutput.coerceIn(DYNAMICS_MIN_DB, 0f) else DYNAMICS_MIN_DB
        val maximumOutput = if (highOutput.isFinite()) highOutput.coerceIn(minimumOutput, 0f) else 0f
        var previousOutput = minimumOutput
        points.filter { it.input.isFinite() && it.output.isFinite() }.sortedBy { it.input }.forEach { point ->
            val input = point.input.coerceIn(DYNAMICS_MIN_DB + DYNAMICS_POINT_GAP, -DYNAMICS_POINT_GAP)
            if (input - previousInput >= DYNAMICS_POINT_GAP * .999f) {
                val id = if (point.id > 0 && point.id !in identifiers) point.id
                else generateSequence(1) { it + 1 }.first { it !in identifiers }
                val output = point.output.coerceIn(previousOutput, maximumOutput)
                normalized.add(DynamicsPointSettings(id, input, output))
                identifiers.add(id)
                previousInput = input
                previousOutput = output
            }
        }
        return copy(points = normalized, lowOutput = minimumOutput, highOutput = maximumOutput,
            attack = if (attack.isFinite()) attack.coerceIn(.1f, 200f) else 10f,
            release = if (release.isFinite()) release.coerceIn(5f, 2000f) else 120f)
    }

    fun curve() = DynamicsCurve(normalized())

    fun addPoint(input: Float? = null, output: Float? = null): DynamicsSettings {
        val current = normalized()
        val curve = DynamicsCurve(current)
        val chosenInput = input ?: if (current.points.none { abs(it.input + 24f) < DYNAMICS_POINT_GAP }) -24f else {
            val gap = curve.nodes.zipWithNext().maxByOrNull { (left, right) -> right.input - left.input }!!
            (gap.first.input + gap.second.input) / 2f
        }
        if (!chosenInput.isFinite() || chosenInput !in (DYNAMICS_MIN_DB + DYNAMICS_POINT_GAP)..-DYNAMICS_POINT_GAP ||
            current.points.any { abs(it.input - chosenInput) < DYNAMICS_POINT_GAP }) return current
        val id = generateSequence(1) { it + 1 }.first { candidate -> current.points.none { it.id == candidate } }
        val left = curve.nodes.last { it.input < chosenInput }
        val right = curve.nodes.first { it.input > chosenInput }
        val chosenOutput = (output?.takeIf { it.isFinite() } ?: curve.outputDb(chosenInput)).coerceIn(left.output, right.output)
        return current.copy(points = (current.points + DynamicsPointSettings(id, chosenInput, chosenOutput)).sortedBy { it.input })
    }

    fun withPoint(id: Int, input: Float, output: Float): DynamicsSettings {
        val current = normalized()
        val finiteOutput = if (output.isFinite()) output else if (id == -1) current.lowOutput else current.highOutput
        if (id == -1) return current.copy(lowOutput = finiteOutput.coerceIn(DYNAMICS_MIN_DB, current.points.firstOrNull()?.output ?: current.highOutput))
        if (id == -2) return current.copy(highOutput = finiteOutput.coerceIn(current.points.lastOrNull()?.output ?: current.lowOutput, 0f))
        val index = current.points.indexOfFirst { it.id == id }
        require(index >= 0)
        val left = current.points.getOrNull(index - 1) ?: DynamicsPointSettings(-1, DYNAMICS_MIN_DB, current.lowOutput)
        val right = current.points.getOrNull(index + 1) ?: DynamicsPointSettings(-2, 0f, current.highOutput)
        val point = current.points[index]
        val minimumInput = left.input + DYNAMICS_POINT_GAP
        val maximumInput = right.input - DYNAMICS_POINT_GAP
        val updated = point.copy(
            input = if (maximumInput < minimumInput) point.input else
                (if (input.isFinite()) input else point.input).coerceIn(minimumInput, maximumInput),
            output = (if (output.isFinite()) output else point.output).coerceIn(left.output, right.output))
        return current.copy(points = current.points.map { if (it.id == id) updated else it })
    }

    fun removePoint(id: Int) = copy(points = points.filterNot { it.id == id })

    fun nativeValues(): FloatArray {
        val current = normalized()
        val nodes = DynamicsCurve(current).nodes
        return FloatArray(3 + nodes.size * 2).also { values ->
            values[0] = if (current.smooth) 1f else 0f
            values[1] = current.attack
            values[2] = current.release
            nodes.forEachIndexed { index, point -> values[3 + index * 2] = point.input; values[4 + index * 2] = point.output }
        }
    }
}

enum class DynamicsRegionType(val label: String) { COMPRESSION("压缩"), EXPANSION("扩展"), CONSTANT_GAIN("等比例") }

data class DynamicsRegion(
    val inputStart: Float, val inputEnd: Float,
    val outputStart: Float, val outputEnd: Float,
    val type: DynamicsRegionType, val minimumSlope: Double, val maximumSlope: Double
)

class DynamicsCurve(settings: DynamicsSettings) {
    val nodes = listOf(DynamicsPointSettings(-1, DYNAMICS_MIN_DB, settings.lowOutput)) + settings.points + DynamicsPointSettings(-2, 0f, settings.highOutput)
    private val smooth = settings.smooth
    private val slopes = DoubleArray(nodes.size - 1) { index ->
        (nodes[index + 1].output.toDouble() - nodes[index].output) / (nodes[index + 1].input.toDouble() - nodes[index].input)
    }
    private val tangents = DoubleArray(nodes.size) { index ->
        when (index) { 0 -> slopes.first(); nodes.lastIndex -> slopes.last(); else -> min(slopes[index - 1], slopes[index]) }
    }
    private val coefficients = Array(slopes.size) { index ->
        val width = nodes[index + 1].input.toDouble() - nodes[index].input
        val height = nodes[index + 1].output.toDouble() - nodes[index].output
        if (!smooth) doubleArrayOf(nodes[index].output.toDouble(), height, 0.0, 0.0)
        else doubleArrayOf(nodes[index].output.toDouble(), width * tangents[index],
            3.0 * height - width * (2.0 * tangents[index] + tangents[index + 1]),
            -2.0 * height + width * (tangents[index] + tangents[index + 1]))
    }
    val bezierControls = Array(coefficients.size) { index ->
        val values = coefficients[index]
        val width = nodes[index + 1].input.toDouble() - nodes[index].input
        floatArrayOf((nodes[index].input + width / 3.0).toFloat(), (values[0] + values[1] / 3.0).toFloat(),
            (nodes[index].input + width * 2.0 / 3.0).toFloat(), (values[0] + (2.0 * values[1] + values[2]) / 3.0).toFloat())
    }

    fun outputDb(inputDb: Float): Float {
        if (inputDb <= DYNAMICS_MIN_DB) return inputDb + nodes.first().output - DYNAMICS_MIN_DB
        if (inputDb >= 0f) return inputDb + nodes.last().output
        var lower = 0
        var upper = nodes.lastIndex
        while (upper - lower > 1) {
            val middle = (lower + upper) / 2
            if (inputDb < nodes[middle].input) upper = middle else lower = middle
        }
        val position = (inputDb.toDouble() - nodes[lower].input) / (nodes[upper].input.toDouble() - nodes[lower].input)
        return evaluate(lower, position).toFloat()
    }

    private fun evaluate(index: Int, position: Double): Double {
        val values = coefficients[index]
        return ((values[3] * position + values[2]) * position + values[1]) * position + values[0]
    }

    private fun derivative(index: Int, position: Double): Double {
        val values = coefficients[index]
        val width = nodes[index + 1].input.toDouble() - nodes[index].input
        return ((3.0 * values[3] * position + 2.0 * values[2]) * position + values[1]) / width
    }

    fun regions(): List<DynamicsRegion> {
        val regions = ArrayList<DynamicsRegion>()
        coefficients.forEachIndexed { index, values ->
            val width = nodes[index + 1].input.toDouble() - nodes[index].input
            val quadratic = 3.0 * values[3]
            val linear = 2.0 * values[2]
            val constant = values[1] - width
            val boundaries = arrayListOf(0.0, 1.0)
            fun addBoundary(position: Double) { if (position > 1e-8 && position < 1.0 - 1e-8) boundaries.add(position) }
            if (abs(quadratic) < 1e-10) {
                if (abs(linear) > 1e-10) addBoundary(-constant / linear)
            } else {
                val discriminant = linear * linear - 4.0 * quadratic * constant
                if (discriminant >= 0.0) {
                    addBoundary((-linear - sqrt(discriminant)) / (2.0 * quadratic))
                    addBoundary((-linear + sqrt(discriminant)) / (2.0 * quadratic))
                }
            }
            boundaries.sorted().distinct().zipWithNext().forEach { (start, end) ->
                if (end - start < 1e-8) return@forEach
                val middleSlope = derivative(index, (start + end) / 2.0)
                val type = when {
                    middleSlope < 1.0 - 1e-7 -> DynamicsRegionType.COMPRESSION
                    middleSlope > 1.0 + 1e-7 -> DynamicsRegionType.EXPANSION
                    else -> DynamicsRegionType.CONSTANT_GAIN
                }
                val extrema = arrayListOf(derivative(index, start), derivative(index, end))
                if (abs(values[3]) > 1e-10) {
                    val position = -values[2] / (3.0 * values[3])
                    if (position > start && position < end) extrema.add(derivative(index, position))
                }
                val region = DynamicsRegion(
                    (nodes[index].input + start * width).toFloat(), (nodes[index].input + end * width).toFloat(),
                    evaluate(index, start).toFloat(), evaluate(index, end).toFloat(), type,
                    max(0.0, extrema.min()), max(0.0, extrema.max()))
                val previous = regions.lastOrNull()
                if (previous != null && previous.type == region.type) {
                    regions[regions.lastIndex] = previous.copy(inputEnd = region.inputEnd, outputEnd = region.outputEnd,
                        minimumSlope = min(previous.minimumSlope, region.minimumSlope), maximumSlope = max(previous.maximumSlope, region.maximumSlope))
                } else regions.add(region)
            }
        }
        return regions
    }
}

internal fun saveDynamics(settings: EffectSettings, preferences: SharedPreferences, editor: SharedPreferences.Editor) {
    val previousCount = preferences.getInt("dynamics.curve.count", 0)
    val dynamics = settings.dynamics.normalized()
    editor.putBoolean("dynamicsEnabled", settings.dynamicsEnabled).putInt("dynamics.curve.count", dynamics.points.size)
        .putBoolean("dynamics.curve.smooth", dynamics.smooth).putFloat("dynamics.curve.attack", dynamics.attack)
        .putFloat("dynamics.curve.release", dynamics.release)
        .putFloat("dynamics.curve.lowOutput", dynamics.lowOutput).putFloat("dynamics.curve.highOutput", dynamics.highOutput)
    for (index in dynamics.points.size until previousCount) {
        listOf("id", "input", "output").forEach { editor.remove("dynamics.curve.$index.$it") }
    }
    dynamics.points.forEachIndexed { index, point ->
        editor.putInt("dynamics.curve.$index.id", point.id)
            .putFloat("dynamics.curve.$index.input", point.input).putFloat("dynamics.curve.$index.output", point.output)
    }
}

internal fun loadDynamics(preferences: SharedPreferences): DynamicsSettings = DynamicsSettings(
    points = List(preferences.getInt("dynamics.curve.count", 0).coerceAtLeast(0)) { index ->
        DynamicsPointSettings(preferences.getInt("dynamics.curve.$index.id", index + 1),
            preferences.getFloat("dynamics.curve.$index.input", -24f), preferences.getFloat("dynamics.curve.$index.output", -24f))
    }, smooth = preferences.getBoolean("dynamics.curve.smooth", false),
    attack = preferences.getFloat("dynamics.curve.attack", 10f), release = preferences.getFloat("dynamics.curve.release", 120f),
    lowOutput = preferences.getFloat("dynamics.curve.lowOutput", DYNAMICS_MIN_DB), highOutput = preferences.getFloat("dynamics.curve.highOutput", 0f)
).normalized()
