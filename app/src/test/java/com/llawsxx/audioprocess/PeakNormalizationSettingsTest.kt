package com.llawsxx.audioprocess

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Test

class PeakNormalizationSettingsTest {
    @Test
    fun nativeValuesMatchTheDedicatedNativeParameterBlock() {
        assertArrayEquals(floatArrayOf(-1.5f, -1f, 0f, 5f, 1000f, 24f, 10000f, 10000f), PeakNormalizationSettings().nativeValues(), 0f)
        val settings = PeakNormalizationSettings(-6f, -2f, true, 30f, 100f, 36f, 1200f, 40f)
        assertArrayEquals(floatArrayOf(-6f, -2f, 1f, 30f, 100f, 36f, 1200f, 40f), settings.nativeValues(), 0f)
    }

    @Test
    fun invalidParametersBecomeFiniteAndBounded() {
        assertEquals(PeakNormalizationSettings(), PeakNormalizationSettings(
            Float.NaN, Float.NEGATIVE_INFINITY, false, Float.POSITIVE_INFINITY, Float.NaN
        ).normalized())
        assertEquals(PeakNormalizationSettings(-30f, 0f, true, 50f, 100f),
            PeakNormalizationSettings(-100f, 2f, true, 90f, -1f).normalized())
        assertEquals(PeakNormalizationSettings(0f, -9f, false, 5f, 3000f),
            PeakNormalizationSettings(20f, -20f, false, 1f, 9000f).normalized())
    }

    @Test
    fun maximumBoostUsesSafeDefaultsAndBounds() {
        listOf(Float.NaN, Float.NEGATIVE_INFINITY, Float.POSITIVE_INFINITY).forEach { invalid ->
            assertEquals(24f, PeakNormalizationSettings(maxBoost = invalid).normalized().maxBoost)
        }
        assertEquals(0f, PeakNormalizationSettings(maxBoost = -10f).normalized().maxBoost)
        assertEquals(60f, PeakNormalizationSettings(maxBoost = 100f).normalized().maxBoost)
        assertEquals(12f, PeakNormalizationSettings(maxBoost = 12f).nativeValues()[5])
    }

    @Test
    fun gainTimesHaveIndependentDefaultsAndBounds() {
        listOf(Float.NaN, Float.NEGATIVE_INFINITY, Float.POSITIVE_INFINITY).forEach { invalid ->
            val settings = PeakNormalizationSettings(gainIncreaseMs = invalid, gainDecreaseMs = invalid).normalized()
            assertEquals(10000f, settings.gainIncreaseMs)
            assertEquals(10000f, settings.gainDecreaseMs)
        }
        val bounded = PeakNormalizationSettings(gainIncreaseMs = -100f, gainDecreaseMs = 60000f).normalized()
        assertEquals(1f, bounded.gainIncreaseMs)
        assertEquals(30000f, bounded.gainDecreaseMs)
        assertEquals(30000f, PeakNormalizationSettings(gainIncreaseMs = 60000f).normalized().gainIncreaseMs)
        assertEquals(1f, PeakNormalizationSettings(gainDecreaseMs = 0f).normalized().gainDecreaseMs)
        assertArrayEquals(floatArrayOf(30000f, 30000f), PeakNormalizationSettings(
            gainIncreaseMs = 30000f, gainDecreaseMs = 30000f).nativeValues().takeLast(2).toFloatArray(), 0f)
        assertArrayEquals(floatArrayOf(321f, 123f), PeakNormalizationSettings(
            gainIncreaseMs = 321f, gainDecreaseMs = 123f).nativeValues().takeLast(2).toFloatArray(), 0f)
    }
}
