package com.llawsxx.audioprocess

import kotlin.math.abs
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class DynamicsSettingsTest {
    private fun example(smooth: Boolean = false) = DynamicsSettings(
        points = listOf(DynamicsPointSettings(1, -20f, -10f)), smooth = smooth)

    @Test
    fun movingMinus20ToMinus10CompressesTheUpper20DbInto10Db() {
        val curve = example().curve()
        assertEquals(-10f, curve.outputDb(-20f), .0001f)
        assertEquals(-5f, curve.outputDb(-10f), .0001f)
        assertEquals(0f, curve.outputDb(0f), 0f)
        val regions = curve.regions()
        assertEquals(listOf(DynamicsRegionType.EXPANSION, DynamicsRegionType.COMPRESSION), regions.map { it.type })
        val compression = regions.last()
        assertEquals(-20f, compression.inputStart, .0001f)
        assertEquals(0f, compression.inputEnd, .0001f)
        assertEquals(.5, compression.minimumSlope, .000001)
        assertEquals(.5, compression.maximumSlope, .000001)
        assertEquals(2.0, 1.0 / compression.minimumSlope, .000001)
    }

    @Test
    fun linearAndSmoothCurvesMatchNativeVectorsAndPassThroughAllNodes() {
        val inputs = listOf(-96f, -77f, -58f, -39f, -20f, -10f, 0f)
        val expectedLinear = listOf(-96f, -74.5f, -53f, -31.5f, -10f, -5f, 0f)
        val expectedSmooth = listOf(-96f, -72.25f, -47f, -24.75f, -10f, -5f, 0f)
        listOf(false, true).forEach { smooth ->
            val curve = example(smooth).curve()
            inputs.forEachIndexed { index, input ->
                assertEquals((if (smooth) expectedSmooth else expectedLinear)[index], curve.outputDb(input), .0001f)
            }
            curve.nodes.forEach { assertEquals(it.output, curve.outputDb(it.input), .0001f) }
        }
    }

    @Test
    fun smoothCurveHasNoOvershootAndItsActualRegionsFollowTheDerivative() {
        val curve = example(true).curve()
        var previous = -96f
        repeat(9601) { index ->
            val input = -96f + index / 100f
            val output = curve.outputDb(input)
            assertTrue(output >= previous - .0001f)
            assertTrue(output in -96f..0f)
            previous = output
        }
        val regions = curve.regions()
        assertEquals(2, regions.size)
        assertTrue(regions.last().inputStart < -20f)
        regions.forEach { region ->
            val middle = (region.inputStart + region.inputEnd) / 2f
            val slope = (curve.outputDb(middle + .01f) - curve.outputDb(middle - .01f)) / .02f
            if (region.type == DynamicsRegionType.COMPRESSION) assertTrue(slope < 1f) else assertTrue(slope > 1f)
        }
        val identity = DynamicsSettings(smooth = true).curve()
        listOf(-96f, -70f, -30f, -1f, 0f).forEach { assertEquals(it, identity.outputDb(it), .0001f) }
    }

    @Test
    fun drawnBezierControlPointsRepresentTheSameNativePolynomial() {
        listOf(false, true).forEach { smooth ->
            val curve = example(smooth).curve()
            curve.bezierControls.forEachIndexed { index, control ->
                repeat(101) { sample ->
                    val position = sample / 100.0
                    val remaining = 1.0 - position
                    val start = curve.nodes[index]
                    val end = curve.nodes[index + 1]
                    val output = remaining * remaining * remaining * start.output +
                        3.0 * remaining * remaining * position * control[1] +
                        3.0 * remaining * position * position * control[3] + position * position * position * end.output
                    val input = (start.input + (end.input - start.input) * position).toFloat()
                    assertEquals(output.toFloat(), curve.outputDb(input), .0001f)
                }
            }
        }
    }

    @Test
    fun nodesAreConfinedBelowZeroAndRemainOrderedWhenDragging() {
        var settings = DynamicsSettings().addPoint(-60f, -50f).addPoint(-20f, -10f)
        val first = settings.points.first()
        settings = settings.withPoint(first.id, 24f, 24f)
        assertEquals(-20.1f, settings.points.first().input, .0001f)
        assertEquals(-10f, settings.points.first().output, .0001f)
        assertTrue(settings.addPoint(6f, -1f).points == settings.points)
        assertTrue(settings.addPoint(-10f, 24f).points.all { it.output <= 0f })
        val removed = settings.removePoint(first.id)
        assertEquals(1, removed.points.size)
        assertEquals(-20f, removed.points.single().input, 0f)
    }

    @Test
    fun addingACollinearNodeDoesNotChangeTheLinearTransferAndCanBeCleared() {
        val settings = example()
        val updated = settings.addPoint(-10f)
        assertEquals(-5f, updated.points.last().output, .0001f)
        repeat(97) { index ->
            val input = -96f + index
            assertEquals(settings.curve().outputDb(input), updated.curve().outputDb(input), .0001f)
        }
        assertEquals(DynamicsSettings(), updated.copy(points = emptyList()))
    }

    @Test
    fun nativeValuesContainOneWholeCurveNotAListOfProcessors() {
        assertEquals(listOf(0f, 10f, 120f, -96f, -96f, -20f, -10f, 0f, 0f), example().nativeValues().toList())
        assertEquals(7, DynamicsSettings().nativeValues().size)
        val settings = DynamicsSettings(points = List(257) { index ->
            val input = -95f + index * .36f
            DynamicsPointSettings(index + 1, input, input)
        }).normalized()
        assertEquals(257, settings.points.size)
        assertEquals(3 + 259 * 2, settings.nativeValues().size)
    }

    @Test
    fun malformedPreferencesCannotProduceInvalidNodesOrTimeConstants() {
        val settings = DynamicsSettings(listOf(
            DynamicsPointSettings(1, -20f, 24f), DynamicsPointSettings(1, -60f, -70f),
            DynamicsPointSettings(-1, -40f, -80f), DynamicsPointSettings(9, Float.NaN, -5f),
            DynamicsPointSettings(3, -40f, -10f)), attack = Float.NaN, release = Float.POSITIVE_INFINITY).normalized()
        assertEquals(3, settings.points.size)
        assertEquals(3, settings.points.map { it.id }.toSet().size)
        assertTrue(settings.points.zipWithNext().all { (left, right) -> right.input > left.input && right.output >= left.output })
        assertEquals(10f, settings.attack)
        assertEquals(120f, settings.release)
        assertTrue(settings.nativeValues().all { it.isFinite() })
    }

    @Test
    fun valuesOutsideTheEditableRangeAreNotHardClipped() {
        val curve = example().curve()
        listOf(-120f, -96f, 0f, 6f, 12f, 24f).forEach { input -> assertEquals(input, curve.outputDb(input), 0f) }
    }

    @Test
    fun flatSectionsAreListedAsInfiniteCompressionNotAsFakeInstances() {
        val curve = DynamicsSettings(listOf(DynamicsPointSettings(1, -60f, -30f), DynamicsPointSettings(2, -20f, -30f))).curve()
        val flat = curve.regions().first { abs(it.minimumSlope) < 1e-8 }
        assertEquals(DynamicsRegionType.COMPRESSION, flat.type)
        assertEquals(0.0, flat.minimumSlope, 0.0)
    }

    @Test
    fun endpointOutputsCanBeLoweredForConventionalDownwardCompression() {
        val settings = DynamicsSettings().addPoint(-20f, -20f).withPoint(-2, 24f, -10f)
        val curve = settings.curve()
        assertEquals(0f, curve.nodes.last().input, 0f)
        assertEquals(-10f, curve.outputDb(0f), .0001f)
        assertEquals(-15f, curve.outputDb(-10f), .0001f)
        assertEquals(-4f, curve.outputDb(6f), .0001f)
        assertEquals(.5, curve.regions().last().minimumSlope, .000001)
        val liftedFloor = settings.withPoint(-1, 0f, -90f).curve()
        assertEquals(-96f, liftedFloor.nodes.first().input, 0f)
        assertEquals(-114f, liftedFloor.outputDb(-120f), .0001f)
    }
}
