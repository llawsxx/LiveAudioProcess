package com.llawsxx.audioprocess

import androidx.compose.material3.MaterialTheme
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test

class WavFilePanelTest {
    @get:Rule
    val composeRule = createComposeRule()

    private var stopCount = 0
    private var releaseCount = 0

    private fun showPanel(loaded: Boolean = true, running: Boolean = false, loading: Boolean = false) {
        composeRule.setContent {
            MaterialTheme {
                WavFilePanel(
                    state = WavPlaybackState(name = "test.wav", loaded = loaded, playing = true,
                        positionMs = 1000, durationMs = 5000, sampleRate = 48000, channels = 2, bits = 24),
                    running = running,
                    loading = loading,
                    error = null,
                    onChoose = {},
                    onPlay = {},
                    onStop = { stopCount++ },
                    onRelease = { releaseCount++ },
                    onSeek = {}
                )
            }
        }
    }

    @Test
    fun stopAndReleaseWorkEvenWhenEngineIsOff() {
        showPanel()
        composeRule.onNodeWithText("启动引擎后播放").assertIsNotEnabled()
        composeRule.onNodeWithText("停止").assertIsEnabled().performClick()
        composeRule.onNodeWithText("释放文件").assertIsEnabled().performClick()
        composeRule.runOnIdle {
            assertEquals(1, stopCount)
            assertEquals(1, releaseCount)
        }
    }

    @Test
    fun fileOperationsCannotOverlap() {
        showPanel(running = true, loading = true)
        composeRule.onNodeWithText("停止").assertIsNotEnabled()
        composeRule.onNodeWithText("释放文件").assertIsNotEnabled()
        composeRule.onNodeWithText("更换 WAV 文件").assertIsNotEnabled()
        composeRule.onNodeWithText("暂停").assertIsNotEnabled()
    }

    @Test
    fun unloadedPanelOnlyOffersFileSelection() {
        showPanel(loaded = false)
        composeRule.onNodeWithText("停止").assertDoesNotExist()
        composeRule.onNodeWithText("释放文件").assertDoesNotExist()
        composeRule.onNodeWithText("选择 WAV 文件").assertIsEnabled()
    }
}
