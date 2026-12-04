package com.llawsxx.audioprocess

import android.content.SharedPreferences
import java.lang.reflect.Proxy
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class EffectSettingsTest {
    @Test
    fun graphicalEqSettingsRoundTripForEveryFilterType() {
        EqFilterType.entries.forEach { type ->
            listOf(0, 1, 7, 64, 257).forEach { count ->
                val preferences = memoryPreferences()
                val settings = EffectSettings(
                    dspEnabled = true,
                    eqBands = List(count) { index ->
                        EqBandSettings(type = type, frequency = 150f + index, gain = (index % 12) * 2f, quality = (index % 19) + .3f, enabled = index % 2 == 0)
                    },
                    reverbDecay = 2.5f, loudnessTarget = -20f
                )
                settings.save(preferences)
                assertEquals(settings, EffectSettings.load(preferences))
            }
        }
    }

    @Test
    fun oldEqKeysAreNotMigrated() {
        val preferences = memoryPreferences(mutableMapOf("eqFrequency" to 999f, "eqGain" to 12f, "eq2Q" to 9f))
        assertEquals(defaultEqBands(), EffectSettings.load(preferences).eqBands)
    }

    @Test
    fun editingOneBandPreservesOtherEffectsAndBands() {
        val settings = EffectSettings(eqBands = List(7) { EqBandSettings(frequency = 100f * (it + 1)) }, reverbDecay = 3f, limiterThreshold = -3f)
        val replacement = EqBandSettings(200f, -6f, 2f, EqFilterType.LOW_SHELF, false)
        val updated = settings.withEqBand(2, replacement)
        assertEquals(replacement, updated.eqBands[2])
        assertEquals(settings.eqBands[0], updated.eqBands[0])
        assertEquals(settings.eqBands[3], updated.eqBands[3])
        assertEquals(settings.reverbDecay, updated.reverbDecay)
        assertEquals(settings.limiterThreshold, updated.limiterThreshold)
        assertTrue(settings.eqBands[2].enabled)
        assertFalse(updated.eqBands[2].enabled)
    }

    @Test
    fun addingAndRemovingBandsHasNoFixedCountAndCanReturnToEmpty() {
        val initial = EffectSettings(reverbDecay = 3f)
        var settings = initial
        repeat(257) { index -> settings = settings.addEqBand(EqBandSettings(frequency = 100f + index)) }
        assertEquals(257, settings.eqBands.size)
        assertEquals(initial.reverbDecay, settings.reverbDecay)
        val remaining = settings.removeEqBand(128)
        assertEquals(settings.eqBands.take(128) + settings.eqBands.drop(129), remaining.eqBands)
        repeat(257) { settings = settings.removeEqBand(0) }
        assertEquals(initial, settings)
    }

    @Test
    fun savingFewerBandsRemovesStalePreferencesAndPersistsEmpty() {
        val values = mutableMapOf<String, Any>()
        val preferences = memoryPreferences(values)
        val full = EffectSettings(eqBands = List(9) { EqBandSettings(frequency = 200f + it) })
        full.save(preferences)
        val reduced = full.removeEqBand(3).removeEqBand(7)
        reduced.save(preferences)
        assertEquals(reduced, EffectSettings.load(preferences))
        assertFalse(values.containsKey("graphicEq.7.frequency"))
        assertFalse(values.containsKey("graphicEq.8.enabled"))
        reduced.copy(eqBands = emptyList()).save(preferences)
        assertTrue(EffectSettings.load(preferences).eqBands.isEmpty())
        assertFalse(values.containsKey("graphicEq.0.frequency"))
    }

    @Test
    fun exciterSettingsRoundTripWithoutChangingEqOrOtherEffects() {
        val preferences = memoryPreferences()
        val settings = EffectSettings(
            dspEnabled = true, exciterEnabled = true,
            exciter = HarmonicExciterSettings(4500f, 18f, 25f, 15000f, 65f, -3f),
            eqBands = listOf(EqBandSettings(1000f, 2f)), reverbDecay = 2.5f, loudnessTarget = -20f
        )
        settings.save(preferences)
        assertEquals(settings, EffectSettings.load(preferences))
    }

    @Test
    fun missingExciterPreferencesRemainDisabledAndInvalidValuesAreNormalized() {
        assertFalse(EffectSettings.load(memoryPreferences()).exciterEnabled)
        val preferences = memoryPreferences(mutableMapOf(
            "exciter.frequency" to Float.NaN, "exciter.drive" to Float.POSITIVE_INFINITY,
            "exciter.amount" to -1f, "exciter.even" to 200f
        ))
        val settings = EffectSettings.load(preferences)
        assertFalse(settings.exciterEnabled)
        assertEquals(HarmonicExciterSettings(amount = 0f, even = 100f), settings.exciter)
    }

    @Test
    fun dynamicsCurveSettingsRoundTripAndRemoveStaleNodes() {
        val values = mutableMapOf<String, Any>()
        val preferences = memoryPreferences(values)
        val settings = EffectSettings(dynamicsEnabled = true, dynamics = DynamicsSettings(points = List(257) { index ->
            val input = -95f + index * .36f
            DynamicsPointSettings(index + 1, input, input)
        }, smooth = true, attack = 5f, release = 250f, lowOutput = -95f, highOutput = -1f), loudnessTarget = -20f)
        settings.save(preferences)
        assertEquals(settings, EffectSettings.load(preferences))
        val reduced = settings.copy(dynamics = settings.dynamics.copy(points = settings.dynamics.points.take(2)))
        reduced.save(preferences)
        assertEquals(reduced, EffectSettings.load(preferences))
        assertFalse(values.containsKey("dynamics.curve.2.input"))
        assertFalse(values.containsKey("dynamics.curve.256.id"))
        reduced.copy(dynamics = reduced.dynamics.copy(points = emptyList())).save(preferences)
        assertTrue(EffectSettings.load(preferences).dynamics.points.isEmpty())
        assertFalse(values.containsKey("dynamics.curve.0.id"))
    }

    @Test
    fun missingDynamicsSettingsAreBypassedAndCorruptIdsAreRepaired() {
        val initial = EffectSettings.load(memoryPreferences())
        assertFalse(initial.dynamicsEnabled)
        assertTrue(initial.dynamics.points.isEmpty())
        val restored = EffectSettings.load(memoryPreferences(mutableMapOf(
            "dynamics.curve.count" to 3, "dynamics.curve.0.id" to 7, "dynamics.curve.1.id" to 7, "dynamics.curve.2.id" to -1,
            "dynamics.curve.0.input" to -60f, "dynamics.curve.1.input" to -40f, "dynamics.curve.2.input" to -20f,
            "dynamics.curve.attack" to Float.NaN, "dynamics.curve.release" to 9999f
        )))
        assertEquals(3, restored.dynamics.points.map { it.id }.toSet().size)
        assertTrue(restored.dynamics.points.all { it.id > 0 })
        assertEquals(10f, restored.dynamics.attack)
        assertEquals(2000f, restored.dynamics.release)
    }

    @Test
    fun peakNormalizationRoundTripsIndependentlyOfLoudness() {
        val preferences = memoryPreferences()
        val settings = EffectSettings(
            loudnessEnabled = true, loudnessTarget = -21f, loudnessLra = 12f,
            loudnessTruePeak = -3f, loudnessBoostOnly = true, loudnessLookAhead = 15f,
            loudnessUpdateIntervalMs = 2300f, peakNormalizationEnabled = true,
            peakNormalization = PeakNormalizationSettings(-2.5f, -2f, false, 25f, 300f, 36f, 1234f, 4321f)
        )
        settings.save(preferences)
        assertEquals(settings, EffectSettings.load(preferences))
        val peakOnly = settings.copy(loudnessEnabled = false)
        peakOnly.save(preferences)
        assertEquals(peakOnly, EffectSettings.load(preferences))
        val loudnessOnly = settings.copy(peakNormalizationEnabled = false)
        loudnessOnly.save(preferences)
        assertEquals(loudnessOnly, EffectSettings.load(preferences))
    }

    @Test
    fun missingPeakNormalizationSettingsPreserveExistingLoudnessPreferences() {
        val restored = EffectSettings.load(memoryPreferences(mutableMapOf(
            "loudnessEnabled" to true, "loudnessTarget" to -22f, "loudnessLra" to 9f,
            "loudnessTruePeak" to -2f
        )))
        assertFalse(restored.peakNormalizationEnabled)
        assertEquals(PeakNormalizationSettings(), restored.peakNormalization)
        assertTrue(restored.loudnessEnabled)
        assertEquals(-22f, restored.loudnessTarget)
        assertEquals(9f, restored.loudnessLra)
        assertEquals(-2f, restored.loudnessTruePeak)
    }

    @Test
    fun malformedPeakPreferencesAreNormalizedWithoutChangingLoudness() {
        val preferences = memoryPreferences(mutableMapOf(
            "peakNormalization.target" to Float.NaN, "peakNormalization.ceiling" to Float.POSITIVE_INFINITY,
            "peakNormalization.lookAhead" to -1f, "peakNormalization.updateIntervalMs" to 9999f,
            "peakNormalization.maxBoost" to Float.NaN,
            "peakNormalization.gainIncreaseMs" to Float.NaN,
            "peakNormalization.gainDecreaseMs" to Float.POSITIVE_INFINITY
        ))
        val restored = EffectSettings.load(preferences)
        assertEquals(PeakNormalizationSettings(updateIntervalMs = 3000f), restored.peakNormalization)
        assertEquals(EffectSettings().loudnessTarget, restored.loudnessTarget)
        restored.copy(peakNormalization = PeakNormalizationSettings(-99f, 4f, true, 100f, Float.NaN)).save(preferences)
        assertEquals(PeakNormalizationSettings(-30f, 0f, true, 50f, 1000f), EffectSettings.load(preferences).peakNormalization)
        restored.copy(peakNormalization = PeakNormalizationSettings(maxBoost = 100f)).save(preferences)
        assertEquals(60f, EffectSettings.load(preferences).peakNormalization.maxBoost)
    }

    @Test
    fun oldPeakPreferencesDefaultToTwentyFourDecibelsMaximumBoost() {
        val restored = EffectSettings.load(memoryPreferences(mutableMapOf(
            "peakNormalization.enabled" to true, "peakNormalization.target" to -2f,
            "peakNormalization.updateIntervalMs" to 300f
        )))
        assertTrue(restored.peakNormalizationEnabled)
        assertEquals(PeakNormalizationSettings(target = -2f, updateIntervalMs = 300f, maxBoost = 24f), restored.peakNormalization)
    }

    @Test
    fun oldPeakPreferencesDefaultToTenSecondGainTimes() {
        val preferences = memoryPreferences(mutableMapOf(
            "peakNormalization.enabled" to true, "peakNormalization.maxBoost" to 12f
        ))
        val restored = EffectSettings.load(preferences)
        assertEquals(10000f, restored.peakNormalization.gainIncreaseMs)
        assertEquals(10000f, restored.peakNormalization.gainDecreaseMs)
        assertEquals(12f, restored.peakNormalization.maxBoost)
        restored.copy(peakNormalization = restored.peakNormalization.copy(
            gainIncreaseMs = -100f, gainDecreaseMs = 60000f)).save(preferences)
        val normalized = EffectSettings.load(preferences).peakNormalization
        assertEquals(1f, normalized.gainIncreaseMs)
        assertEquals(30000f, normalized.gainDecreaseMs)
        assertEquals(12f, normalized.maxBoost)
    }

    private fun memoryPreferences(values: MutableMap<String, Any> = mutableMapOf()): SharedPreferences {
        val editor = Proxy.newProxyInstance(
            SharedPreferences.Editor::class.java.classLoader, arrayOf(SharedPreferences.Editor::class.java)
        ) { proxy, method, arguments ->
            when {
                method.name.startsWith("put") -> {
                    values[arguments[0] as String] = arguments[1]
                    proxy
                }
                method.name == "apply" -> null
                method.name == "remove" -> {
                    values.remove(arguments[0] as String)
                    proxy
                }
                else -> error("Unexpected editor method: ${method.name}")
            }
        }
        return Proxy.newProxyInstance(
            SharedPreferences::class.java.classLoader, arrayOf(SharedPreferences::class.java)
        ) { _, method, arguments ->
            when (method.name) {
                "edit" -> editor
                "getFloat", "getBoolean", "getInt" -> values[arguments[0] as String] ?: arguments[1]
                else -> error("Unexpected preferences method: ${method.name}")
            }
        } as SharedPreferences
    }
}
