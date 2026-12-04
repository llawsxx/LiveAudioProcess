package com.llawsxx.audioprocess

data class WavPlaybackState(
    val name: String = "",
    val loaded: Boolean = false,
    val playing: Boolean = false,
    val positionMs: Long = 0,
    val durationMs: Long = 0,
    val sampleRate: Int = 0,
    val channels: Int = 0,
    val bits: Int = 0,
    val floatingPoint: Boolean = false,
    val error: Boolean = false
) {
    companion object {
        fun fromNative(name: String, values: LongArray): WavPlaybackState {
            if (values.size < 9 || values[0] == 0L) return WavPlaybackState()
            val duration = values[3].coerceAtLeast(0)
            return WavPlaybackState(name, true, values[1] != 0L, values[2].coerceIn(0, duration),
                duration, values[4].toInt(), values[5].toInt(), values[6].toInt(), values[7] == 3L, values[8] != 0L)
        }
    }
}

fun wavTimeLabel(milliseconds: Long): String {
    val seconds = milliseconds.coerceAtLeast(0) / 1000
    return if (seconds >= 3600) "%d:%02d:%02d".format(seconds / 3600, seconds / 60 % 60, seconds % 60)
    else "%d:%02d".format(seconds / 60, seconds % 60)
}
