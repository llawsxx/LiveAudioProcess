package com.llawsxx.audioprocess

internal data class UsbHostDeviceSelection(val inputKey: String, val outputKey: String) {
    fun <Device> resolve(input: Device?, output: Device?, deviceKey: (Device) -> String): Pair<Device?, Device?> {
        if (input == null || output == null || deviceKey(input) != deviceKey(output) ||
            inputKey == outputKey || inputKey == USB_HOST_DEVICE_AUTO || outputKey == USB_HOST_DEVICE_AUTO)
            return input to output
        val resolvedKey = deviceKey(input)
        return when (resolvedKey) {
            inputKey -> input to null
            outputKey -> null to output
            else -> null to null
        }
    }

    companion object {
        fun restore(inputKey: String?, outputKey: String?, legacyKey: String?): UsbHostDeviceSelection {
            val fallback = legacyKey ?: USB_HOST_DEVICE_AUTO
            return UsbHostDeviceSelection(inputKey ?: fallback, outputKey ?: fallback)
        }
    }
}

internal class UsbHostConnections<Connection>(private val closeConnection: (Connection) -> Unit) {
    private val connections = mutableMapOf<String, Connection>()

    fun open(deviceName: String, openConnection: () -> Connection?): Connection? {
        if (connections.containsKey(deviceName)) return connections[deviceName]
        val connection = openConnection() ?: return null
        connections[deviceName] = connection
        return connection
    }

    fun close() {
        val opened = connections.values.toList()
        connections.clear()
        opened.forEach(closeConnection)
    }
}
