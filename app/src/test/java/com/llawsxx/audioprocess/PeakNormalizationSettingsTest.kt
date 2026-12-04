package com.llawsxx.audioprocess

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Test

class PeakNormalizationSettingsTest {
    @Test
    fun nativeValuesMatchTheDedicatedNativeParameterBlock() {
        assertArrayEquals(floatArrayOf(-1.5f, -1f, 0f, 5f, 1000f, 24f), PeakNormalizationSettings().nativeValues(), 0f)
        val settings = PeakNormalizationSettings(-6f, -2f, true, 30f, 100f, 36f)
        assertArrayEquals(floatArrayOf(-6f, -2f, 1f, 30f, 100f, 36f), settings.nativeValues(), 0f)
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
}
