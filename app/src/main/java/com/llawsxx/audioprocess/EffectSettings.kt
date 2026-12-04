package com.llawsxx.audioprocess

import android.content.SharedPreferences

data class EffectSettings(
    val dspEnabled: Boolean = false, val eqEnabled: Boolean = true, val reverbEnabled: Boolean = true, val limiterEnabled: Boolean = true, val loudnessEnabled: Boolean = true,
    val eqBands: List<EqBandSettings> = defaultEqBands(),
    val exciterEnabled: Boolean = false,
    val exciter: HarmonicExciterSettings = HarmonicExciterSettings(),
    val reverbRoom: Float = 42f, val reverbDecay: Float = 1.8f, val reverbDamping: Float = 35f, val reverbMix: Float = 18f,
    val limiterInputGain: Float = 0f, val limiterThreshold: Float = -.5f, val limiterRelease: Float = 80f, val limiterCeiling: Float = -.5f, val limiterLookAhead: Float = 1f, val limiterAdaptiveRelease: Boolean = false,
    val loudnessTarget: Float = -16f, val loudnessLra: Float = 7f, val loudnessTruePeak: Float = -1f,
    val loudnessBoostOnly: Boolean = false, val loudnessLookAhead: Float = 5f,
    val loudnessUpdateIntervalMs: Float = 1000f,
    val peakNormalizationEnabled: Boolean = false,
    val peakNormalization: PeakNormalizationSettings = PeakNormalizationSettings(),
    val dynamicsEnabled: Boolean = false,
    val dynamics: DynamicsSettings = DynamicsSettings()
) {
    fun withEqBand(index: Int, band: EqBandSettings): EffectSettings {
        require(index in eqBands.indices)
        return copy(eqBands = eqBands.mapIndexed { position, current -> if (position == index) band.normalized() else current })
    }

    fun addEqBand(band: EqBandSettings = EqBandSettings()): EffectSettings = copy(eqBands = eqBands + band.normalized())

    fun removeEqBand(index: Int): EffectSettings {
        require(index in eqBands.indices)
        return copy(eqBands = eqBands.filterIndexed { position, _ -> position != index })
    }

    fun save(p: SharedPreferences) {
        val previousBandCount = p.getInt("graphicEq.count", 0)
        val harmonic = exciter.normalized()
        val peak = peakNormalization.normalized()
        val editor = p.edit()
            .putBoolean("dspEnabled", dspEnabled).putBoolean("eqEnabled", eqEnabled).putBoolean("reverbEnabled", reverbEnabled).putBoolean("limiterEnabled", limiterEnabled).putBoolean("loudnessEnabled", loudnessEnabled)
            .putFloat("reverbRoom", reverbRoom).putFloat("reverbDecay", reverbDecay).putFloat("reverbDamping", reverbDamping).putFloat("reverbMix", reverbMix)
            .putFloat("limiterInputGain", limiterInputGain).putFloat("limiterThreshold", limiterThreshold).putFloat("limiterRelease", limiterRelease).putFloat("limiterCeiling", limiterCeiling).putFloat("limiterLookAhead", limiterLookAhead).putBoolean("limiterAdaptiveRelease", limiterAdaptiveRelease)
            .putFloat("loudnessTarget", loudnessTarget).putFloat("loudnessLra", loudnessLra).putFloat("loudnessTruePeak", loudnessTruePeak).putBoolean("loudnessBoostOnly", loudnessBoostOnly).putFloat("loudnessLookAhead", loudnessLookAhead).putFloat("loudnessUpdateIntervalMs", loudnessUpdateIntervalMs)
            .putBoolean("peakNormalization.enabled", peakNormalizationEnabled)
            .putFloat("peakNormalization.target", peak.target).putFloat("peakNormalization.ceiling", peak.ceiling)
            .putBoolean("peakNormalization.boostOnly", peak.boostOnly)
            .putFloat("peakNormalization.lookAhead", peak.lookAhead).putFloat("peakNormalization.updateIntervalMs", peak.updateIntervalMs)
            .putFloat("peakNormalization.maxBoost", peak.maxBoost)
            .putFloat("peakNormalization.gainIncreaseMs", peak.gainIncreaseMs)
            .putFloat("peakNormalization.gainDecreaseMs", peak.gainDecreaseMs)
            .putBoolean("exciterEnabled", exciterEnabled)
            .putFloat("exciter.frequency", harmonic.frequency).putFloat("exciter.drive", harmonic.drive)
            .putFloat("exciter.amount", harmonic.amount).putFloat("exciter.tone", harmonic.tone)
            .putFloat("exciter.even", harmonic.even).putFloat("exciter.outputGain", harmonic.outputGain)
        editor.putInt("graphicEq.count", eqBands.size)
        for (index in eqBands.size until previousBandCount) {
            listOf("frequency", "gain", "quality", "type", "enabled").forEach { key ->
                editor.remove("graphicEq.$index.$key")
            }
        }
        eqBands.forEachIndexed { index, value ->
            val band = value.normalized()
            val prefix = "graphicEq.$index."
            editor.putFloat(prefix + "frequency", band.frequency)
                .putFloat(prefix + "gain", band.gain)
                .putFloat(prefix + "quality", band.quality)
                .putInt(prefix + "type", band.type.id)
                .putBoolean(prefix + "enabled", band.enabled)
        }
        saveDynamics(this, p, editor)
        editor.apply()
    }

    companion object {
        fun load(p: SharedPreferences) = EffectSettings(
            dspEnabled = p.getBoolean("dspEnabled", false),
            dynamicsEnabled = p.getBoolean("dynamicsEnabled", false),
            dynamics = loadDynamics(p),
            eqEnabled = p.getBoolean("eqEnabled", true),
            reverbEnabled = p.getBoolean("reverbEnabled", true),
            limiterEnabled = p.getBoolean("limiterEnabled", true),
            loudnessEnabled = p.getBoolean("loudnessEnabled", true),
            peakNormalizationEnabled = p.getBoolean("peakNormalization.enabled", false),
            peakNormalization = PeakNormalizationSettings(
                target = p.getFloat("peakNormalization.target", -1.5f), ceiling = p.getFloat("peakNormalization.ceiling", -1f),
                boostOnly = p.getBoolean("peakNormalization.boostOnly", false), lookAhead = p.getFloat("peakNormalization.lookAhead", 5f),
                updateIntervalMs = p.getFloat("peakNormalization.updateIntervalMs", 1000f),
                maxBoost = p.getFloat("peakNormalization.maxBoost", 24f),
                gainIncreaseMs = p.getFloat("peakNormalization.gainIncreaseMs", 10000f),
                gainDecreaseMs = p.getFloat("peakNormalization.gainDecreaseMs", 10000f)
            ).normalized(),
            exciterEnabled = p.getBoolean("exciterEnabled", false),
            exciter = HarmonicExciterSettings(
                frequency = p.getFloat("exciter.frequency", 3000f), drive = p.getFloat("exciter.drive", 12f),
                amount = p.getFloat("exciter.amount", 15f), tone = p.getFloat("exciter.tone", 16000f),
                even = p.getFloat("exciter.even", 25f), outputGain = p.getFloat("exciter.outputGain", 0f)
            ).normalized(),
            eqBands = List(p.getInt("graphicEq.count", 0).coerceAtLeast(0)) { index ->
                val defaults = EqBandSettings()
                val prefix = "graphicEq.$index."
                EqBandSettings(
                    frequency = p.getFloat(prefix + "frequency", defaults.frequency),
                    gain = p.getFloat(prefix + "gain", defaults.gain),
                    quality = p.getFloat(prefix + "quality", defaults.quality),
                    type = EqFilterType.fromId(p.getInt(prefix + "type", defaults.type.id)),
                    enabled = p.getBoolean(prefix + "enabled", defaults.enabled)
                ).normalized()
            },
            reverbRoom = p.getFloat("reverbRoom", 42f), reverbDecay = p.getFloat("reverbDecay", 1.8f),
            reverbDamping = p.getFloat("reverbDamping", 35f), reverbMix = p.getFloat("reverbMix", 18f),
            limiterInputGain = p.getFloat("limiterInputGain", 0f), limiterThreshold = p.getFloat("limiterThreshold", -.5f),
            limiterRelease = p.getFloat("limiterRelease", 80f), limiterCeiling = p.getFloat("limiterCeiling", -.5f),
            limiterLookAhead = p.getFloat("limiterLookAhead", 1f).coerceIn(0f, 50f), limiterAdaptiveRelease = p.getBoolean("limiterAdaptiveRelease", false),
            loudnessTarget = p.getFloat("loudnessTarget", -16f), loudnessLra = p.getFloat("loudnessLra", 7f), loudnessTruePeak = p.getFloat("loudnessTruePeak", -1f),
            loudnessBoostOnly = p.getBoolean("loudnessBoostOnly", false), loudnessLookAhead = p.getFloat("loudnessLookAhead", 5f).coerceIn(5f, 50f),
            loudnessUpdateIntervalMs = p.getFloat("loudnessUpdateIntervalMs", 1000f).coerceIn(100f, 3000f)
        )
    }
}
