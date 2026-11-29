package com.llawsxx.audioprocess

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Test

class UsbHostDevicesTest {
    @Test
    fun sameDeviceAndAutomaticSelectionMayShareOneDevice() {
        val shared = "usb:shared"
        assertEquals(shared to shared, UsbHostDeviceSelection(shared, shared).resolve(shared, shared) { it })
        assertEquals(shared to shared, UsbHostDeviceSelection(USB_HOST_DEVICE_AUTO, shared).resolve(shared, shared) { it })
        assertEquals(shared to shared, UsbHostDeviceSelection(shared, USB_HOST_DEVICE_AUTO).resolve(shared, shared) { it })
    }

    @Test
    fun differentDevicesStayIndependent() {
        val selection = UsbHostDeviceSelection("usb:input", "usb:output")
        assertEquals("usb:input" to "usb:output", selection.resolve("usb:input", "usb:output") { it })
        assertEquals("usb:new-input" to "usb:new-output", selection.resolve("usb:new-input", "usb:new-output") { it })
        assertEquals("usb:input" to null, selection.resolve("usb:input", null) { it })
        assertEquals(null to "usb:output", selection.resolve(null, "usb:output") { it })
    }

    @Test
    fun disconnectedInputCannotFallBackToTheSelectedOutputOfTheSameModel() {
        val selection = UsbHostDeviceSelection("usb:input", "usb:output")
        assertEquals(null to "usb:output", selection.resolve("usb:output", "usb:output") { it })
    }

    @Test
    fun disconnectedOutputCannotFallBackToTheSelectedInputOfTheSameModel() {
        val selection = UsbHostDeviceSelection("usb:input", "usb:output")
        assertEquals("usb:input" to null, selection.resolve("usb:input", "usb:input") { it })
    }

    @Test
    fun ambiguousReconnectedDeviceDoesNotMergeTwoExplicitSelections() {
        val selection = UsbHostDeviceSelection("usb:input", "usb:output")
        assertEquals(null to null, selection.resolve("usb:new", "usb:new") { it })
    }

    @Test
    fun legacyDeviceSelectionIsRestoredForBothDirections() {
        assertEquals(UsbHostDeviceSelection("usb:old", "usb:old"), UsbHostDeviceSelection.restore(null, null, "usb:old"))
    }

    @Test
    fun independentDeviceSelectionsOverrideLegacySelection() {
        assertEquals(UsbHostDeviceSelection("usb:input", "usb:output"), UsbHostDeviceSelection.restore("usb:input", "usb:output", "usb:old"))
    }

    @Test
    fun missingDirectionFallsBackToLegacySelection() {
        assertEquals(UsbHostDeviceSelection("usb:input", "usb:old"), UsbHostDeviceSelection.restore("usb:input", null, "usb:old"))
        assertEquals(UsbHostDeviceSelection("usb:old", "usb:output"), UsbHostDeviceSelection.restore(null, "usb:output", "usb:old"))
    }

    @Test
    fun newInstallDefaultsBothDirectionsToAutomatic() {
        assertEquals(UsbHostDeviceSelection(USB_HOST_DEVICE_AUTO, USB_HOST_DEVICE_AUTO), UsbHostDeviceSelection.restore(null, null, null))
    }

    @Test
    fun samePhysicalDeviceIsOpenedAndClosedOnlyOnce() {
        var openCount = 0
        var closeCount = 0
        val pool = UsbHostConnections<Any> { closeCount++ }
        val input = pool.open("/dev/usb/1") { openCount++; Any() }
        val output = pool.open("/dev/usb/1") { openCount++; Any() }
        assertSame(input, output)
        assertEquals(1, openCount)
        pool.close()
        pool.close()
        assertEquals(1, closeCount)
    }

    @Test
    fun differentDevicesHaveIndependentConnections() {
        val closed = mutableListOf<Any>()
        val pool = UsbHostConnections<Any> { closed += it }
        val input = pool.open("/dev/usb/1") { Any() }
        val output = pool.open("/dev/usb/2") { Any() }
        assertNotSame(input, output)
        pool.close()
        assertEquals(listOf(input, output), closed)
    }

    @Test
    fun failedOpenDoesNotDiscardTheOtherConnectionAndCanBeRetried() {
        val closed = mutableListOf<Any>()
        val pool = UsbHostConnections<Any> { closed += it }
        val input = pool.open("/dev/usb/1") { Any() }
        assertNull(pool.open("/dev/usb/2") { null })
        val output = pool.open("/dev/usb/2") { Any() }
        pool.close()
        assertEquals(listOf(input, output), closed)
    }

    @Test
    fun reconnectAfterCloseCreatesANewConnection() {
        val pool = UsbHostConnections<Any> {}
        val first = pool.open("/dev/usb/1") { Any() }
        pool.close()
        val reconnected = pool.open("/dev/usb/1") { Any() }
        assertNotSame(first, reconnected)
        pool.close()
    }
}
