package com.llawsxx.audioprocess

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class WavPlaybackStateTest {
    @Test
    fun nativeStatusMatchesThePlaybackContract() {
        val state = WavPlaybackState.fromNative("音乐.wav", longArrayOf(1, 1, 1234, 9000, 48000, 2, 24, 1, 0))
        assertEquals("音乐.wav", state.name)
        assertTrue(state.loaded)
        assertTrue(state.playing)
        assertEquals(1234L, state.positionMs)
        assertEquals(9000L, state.durationMs)
        assertEquals(48000, state.sampleRate)
        assertEquals(2, state.channels)
        assertEquals(24, state.bits)
        assertFalse(state.floatingPoint)
        assertFalse(state.error)
    }

    @Test
    fun unavailableStatusAndBadPositionsAreSafe() {
        assertEquals(WavPlaybackState(), WavPlaybackState.fromNative("旧文件.wav", longArrayOf(1)))
        assertEquals(WavPlaybackState(), WavPlaybackState.fromNative("旧文件.wav", LongArray(9)))
        val state = WavPlaybackState.fromNative("float.wav", longArrayOf(1, 0, 12000, 9000, 44100, 1, 32, 3, 1))
        assertEquals(9000L, state.positionMs)
        assertTrue(state.floatingPoint)
        assertTrue(state.error)
        assertFalse(state.playing)
        assertEquals(0L, WavPlaybackState.fromNative("x", longArrayOf(1, 0, -2, -1, 8000, 1, 8, 1, 0)).positionMs)
    }

    @Test
    fun timeLabelsIncludeHoursForLongRecordings() {
        assertEquals("0:00", wavTimeLabel(-1))
        assertEquals("0:01", wavTimeLabel(1999))
        assertEquals("2:03", wavTimeLabel(123000))
        assertEquals("1:02:03", wavTimeLabel(3723000))
    }
}
