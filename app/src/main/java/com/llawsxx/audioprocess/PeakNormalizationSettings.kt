package com.llawsxx.audioprocess

data class PeakNormalizationSettings(
    val target: Float = -1.5f,
    val ceiling: Float = -1f,
    val boostOnly: Boolean = false,
    val lookAhead: Float = 5f,
    val updateIntervalMs: Float = 1000f,
    val maxBoost: Float = 24f,
    val gainIncreaseMs: Float = 10000f,
    val gainDecreaseMs: Float = 10000f
) {
    fun normalized(): PeakNormalizationSettings = copy(
        target = finiteRange(target, -1.5f, -30f, 0f),
        ceiling = finiteRange(ceiling, -1f, -9f, 0f),
        lookAhead = finiteRange(lookAhead, 5f, 5f, 50f),
        updateIntervalMs = finiteRange(updateIntervalMs, 1000f, 100f, 3000f),
        maxBoost = finiteRange(maxBoost, 24f, 0f, 60f),
        gainIncreaseMs = finiteRange(gainIncreaseMs, 10000f, 1f, 30000f),
        gainDecreaseMs = finiteRange(gainDecreaseMs, 10000f, 1f, 30000f)
    )

    fun nativeValues(): FloatArray = normalized().let { settings ->
        floatArrayOf(settings.target, settings.ceiling, if (settings.boostOnly) 1f else 0f,
            settings.lookAhead, settings.updateIntervalMs, settings.maxBoost,
            settings.gainIncreaseMs, settings.gainDecreaseMs)
    }
}

private fun finiteRange(value: Float, fallback: Float, minimum: Float, maximum: Float): Float =
    if (value.isFinite()) value.coerceIn(minimum, maximum) else fallback
