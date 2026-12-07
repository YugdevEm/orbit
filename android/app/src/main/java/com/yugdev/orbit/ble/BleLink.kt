package com.yugdev.orbit.ble

import android.Manifest
import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import android.os.SystemClock
import android.util.Log
import androidx.core.content.ContextCompat
import org.json.JSONObject
import java.util.concurrent.atomic.AtomicInteger

/**
 * Phone side of the BLE link: scan by service UUID, connect as a GATT client,
 * and write the latest navigation state to the display.
 *
 * The display is a peripheral that advertises [OrbitProtocol.SERVICE_UUID]; the
 * phone never advertises. Android has no public API that lists active BLE
 * connections, so discovery is a filtered scan, and the service UUID is the
 * identity (the `Orbit-XXXX` name is only a label).
 *
 * All state is owned by the main thread. Callers can post from any thread.
 */
object BleLink {

    enum class State { STOPPED, BLUETOOTH_OFF, NO_PERMISSION, IDLE, SCANNING, CONNECTING, CONNECTED, ERROR }

    data class Device(val name: String?, val address: String, val rssi: Int)

    data class Status(
        val state: State = State.STOPPED,
        val deviceName: String? = null,
        val address: String? = null,
        val message: String? = null,
        val firmware: String? = null,
        val batteryPercent: Int? = null,
        val lastManeuver: Maneuver? = null
    )

    private const val TAG = "OrbitBle"
    private const val PREFS = "orbit"
    private const val KEY_ADDRESS = "display_address"
    private const val KEY_NAME = "display_name"
    private const val SCAN_MS = 12_000L
    private const val WRITE_TIMEOUT_MS = 2_000L
    private const val FRESH_STATE_MS = 60_000L
    private const val MAX_BACKOFF_MS = 30_000L

    @Volatile
    var status: Status = Status()
        private set

    @Volatile
    var scanResults: List<Device> = emptyList()
        private set

    private val handler = Handler(Looper.getMainLooper())
    private val sequence = AtomicInteger(0)

    private var appContext: Context? = null
    private var adapter: BluetoothAdapter? = null
    private var gatt: BluetoothGatt? = null
    private var navCharacteristic: BluetoothGattCharacteristic? = null
    private var statusCharacteristic: BluetoothGattCharacteristic? = null

    private var started = false
    private var manualDisconnect = false
    private var scanning = false
    private var connecting = false
    private var writeInFlight = false
    private var backoffMs = 1_000L

    private var pendingState: NavigationState? = null
    private var pendingType = OrbitProtocol.TYPE_STATE
    private var lastState: NavigationState? = null
    private var lastStateAt = 0L

    private val devices = LinkedHashMap<String, Device>()

    fun start(context: Context) {
        val app = context.applicationContext
        handler.post {
            appContext = app
            if (!started) {
                started = true
                val manager = app.getSystemService(BluetoothManager::class.java)
                adapter = manager?.adapter
            }
            refreshAvailability()
        }
    }

    /** Start and always try the saved display, even after a manual disconnect. */
    fun resume(context: Context) {
        val app = context.applicationContext
        handler.post {
            appContext = app
            manualDisconnect = false
            if (!started) {
                started = true
                val manager = app.getSystemService(BluetoothManager::class.java)
                adapter = manager?.adapter
            }
            refreshAvailability()
        }
    }

    fun stop() {
        handler.post {
            started = false
            manualDisconnect = false
            handler.removeCallbacks(reconnect)
            stopScanInternal()
            closeGatt()
            pendingState = null
            lastState = null
            devices.clear()
            scanResults = emptyList()
            setStatus(Status(State.STOPPED))
        }
    }

    fun beginScan(context: Context) {
        val app = context.applicationContext
        handler.post {
            appContext = app
            started = true
            manualDisconnect = false
            val manager = app.getSystemService(BluetoothManager::class.java)
            adapter = manager?.adapter
            val a = adapter
            if (a == null) {
                setStatus(Status(State.ERROR, message = "Bluetooth not supported"))
                return@post
            }
            if (!hasPermissions(app)) {
                setStatus(Status(State.NO_PERMISSION))
                return@post
            }
            if (!isAdapterEnabled(a)) {
                setStatus(Status(State.BLUETOOTH_OFF))
                return@post
            }
            if (gatt != null || connecting) return@post
            startScanInternal()
        }
    }

    fun stopScan() {
        handler.post {
            stopScanInternal()
            if (gatt == null && !connecting) {
                devices.clear()
                scanResults = emptyList()
                setStatus(Status(State.IDLE))
            }
        }
    }

    fun connect(address: String, name: String?) {
        handler.post {
            val ctx = appContext ?: return@post
            if (!hasPermissions(ctx)) {
                setStatus(Status(State.NO_PERMISSION))
                return@post
            }
            manualDisconnect = false
            backoffMs = 1_000L
            stopScanInternal()
            prefs(ctx).edit()
                .putString(KEY_ADDRESS, address)
                .putString(KEY_NAME, name)
                .apply()
            connectInternal(address, name)
        }
    }

    fun disconnect(forget: Boolean) {
        handler.post {
            manualDisconnect = true
            handler.removeCallbacks(reconnect)
            stopScanInternal()
            if (forget) {
                appContext?.let {
                    prefs(it).edit().remove(KEY_ADDRESS).remove(KEY_NAME).apply()
                }
            }
            closeGatt()
            pendingState = null
            lastState = null
            devices.clear()
            scanResults = emptyList()
            setStatus(Status(State.IDLE))
        }
    }

    /** Called from the notification listener for a navigation post. */
    fun offerNotification(record: JSONObject) {
        if (record.optString("category") != "navigation") return
        val state = ManeuverClassifier.classify(
            title = record.optString("title"),
            subText = record.optString("subText"),
            text = record.optString("text")
        ) ?: return
        offerState(state)
    }

    fun offerState(state: NavigationState) {
        handler.post {
            if (!started) return@post
            lastState = state
            lastStateAt = SystemClock.elapsedRealtime()
            pendingState = state
            pendingType = OrbitProtocol.TYPE_STATE
            pump()
        }
    }

    /** Repeats the current state every 5 s so the display can detect a dead link. */
    fun sendHeartbeat() {
        handler.post {
            if (!started || status.state != State.CONNECTED) return@post
            val state = lastState ?: return@post
            if (SystemClock.elapsedRealtime() - lastStateAt > FRESH_STATE_MS) return@post
            pendingState = state
            pendingType = OrbitProtocol.TYPE_HEARTBEAT
            pump()
        }
    }

    fun sendIdle() {
        handler.post {
            if (!started) return@post
            lastState = null
            lastStateAt = 0L
            pendingState = NavigationState(Maneuver.NONE, navigating = false)
            pendingType = OrbitProtocol.TYPE_IDLE
            pump()
        }
    }

    fun hasPermissions(context: Context): Boolean = requiredPermissions().all {
        ContextCompat.checkSelfPermission(context, it) == PackageManager.PERMISSION_GRANTED
    }

    fun requiredPermissions(): Array<String> = if (Build.VERSION.SDK_INT >= 31) {
        arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
    } else {
        arrayOf(Manifest.permission.BLUETOOTH, Manifest.permission.ACCESS_FINE_LOCATION)
    }

    // ---------------------------------------------------------------- internals

    private fun refreshAvailability() {
        val ctx = appContext ?: return
        val a = adapter
        when {
            a == null -> setStatus(Status(State.ERROR, message = "Bluetooth not supported"))
            !hasPermissions(ctx) -> setStatus(Status(State.NO_PERMISSION))
            !isAdapterEnabled(a) -> setStatus(Status(State.BLUETOOTH_OFF))
            else -> if (gatt == null && !connecting && !scanning) autoConnect()
        }
    }

    private fun autoConnect() {
        val ctx = appContext ?: return
        if (!started || manualDisconnect) return
        if (!hasPermissions(ctx)) {
            setStatus(Status(State.NO_PERMISSION))
            return
        }
        val a = adapter ?: return
        if (!isAdapterEnabled(a)) {
            setStatus(Status(State.BLUETOOTH_OFF))
            return
        }
        if (gatt != null || connecting || scanning) return
        val address = prefs(ctx).getString(KEY_ADDRESS, null)
        if (address == null) {
            setStatus(Status(State.IDLE))
            return
        }
        connectInternal(address, prefs(ctx).getString(KEY_NAME, null))
    }

    @SuppressLint("MissingPermission")
    private fun isAdapterEnabled(adapter: BluetoothAdapter): Boolean =
        runCatching { adapter.isEnabled }.getOrDefault(false)

    @SuppressLint("MissingPermission")
    private fun startScanInternal() {
        val a = adapter ?: return
        val scanner = a.bluetoothLeScanner
        if (scanner == null) {
            setStatus(Status(State.ERROR, message = "Scanner unavailable"))
            return
        }
        if (scanning) return
        devices.clear()
        scanResults = emptyList()
        scanning = true
        setStatus(Status(State.SCANNING))
        val filters = listOf(
            ScanFilter.Builder()
                .setServiceUuid(ParcelUuid(OrbitProtocol.SERVICE_UUID))
                .build()
        )
        val settings = ScanSettings.Builder()
            .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY)
            .build()
        runCatching { scanner.startScan(filters, settings, scanCallback) }
            .onFailure {
                scanning = false
                setStatus(Status(State.ERROR, message = it.javaClass.simpleName))
            }
        handler.postDelayed(stopScanRunnable, SCAN_MS)
    }

    @SuppressLint("MissingPermission")
    private fun stopScanInternal() {
        handler.removeCallbacks(stopScanRunnable)
        if (!scanning) return
        scanning = false
        runCatching { adapter?.bluetoothLeScanner?.stopScan(scanCallback) }
    }

    @SuppressLint("MissingPermission")
    private fun connectInternal(address: String, name: String?) {
        val ctx = appContext ?: return
        val a = adapter ?: return
        if (!isAdapterEnabled(a)) {
            setStatus(Status(State.BLUETOOTH_OFF))
            return
        }
        if (!hasPermissions(ctx)) {
            setStatus(Status(State.NO_PERMISSION))
            return
        }
        if (gatt != null || connecting) return
        val device = runCatching { a.getRemoteDevice(address) }.getOrNull()
        if (device == null) {
            setStatus(Status(State.ERROR, message = "Bad address"))
            return
        }
        connecting = true
        setStatus(Status(State.CONNECTING, deviceName = name, address = address))
        val created = runCatching {
            device.connectGatt(ctx, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
        }.getOrNull()
        if (created == null) {
            connecting = false
            setStatus(Status(State.ERROR, message = "connectGatt failed"))
            scheduleReconnect()
            return
        }
        gatt = created
    }

    @SuppressLint("MissingPermission")
    private fun closeGatt() {
        handler.removeCallbacks(writeTimeout)
        writeInFlight = false
        navCharacteristic = null
        statusCharacteristic = null
        val current = gatt
        gatt = null
        runCatching { current?.disconnect() }
        runCatching { current?.close() }
        pendingState = null
    }

    private fun fail(message: String) {
        connecting = false
        closeGatt()
        setStatus(Status(State.ERROR, message = message))
        if (started && !manualDisconnect) scheduleReconnect()
    }

    private fun scheduleReconnect() {
        handler.removeCallbacks(reconnect)
        handler.postDelayed(reconnect, backoffMs)
        backoffMs = (backoffMs * 2).coerceAtMost(MAX_BACKOFF_MS)
    }

    private fun setStatus(next: Status) {
        status = next
        Log.d(TAG, "state=${next.state} name=${next.deviceName} message=${next.message}")
    }

    private fun prefs(context: Context) =
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    @SuppressLint("MissingPermission")
    private fun pump() {
        val g = gatt ?: return
        val characteristic = navCharacteristic ?: return
        if (status.state != State.CONNECTED || writeInFlight) return
        val state = pendingState ?: return
        val type = pendingType
        pendingState = null
        writeInFlight = true

        val bytes = OrbitProtocol.encodeNav(type, state, sequence.incrementAndGet())
        val accepted = if (Build.VERSION.SDK_INT >= 33) {
            g.writeCharacteristic(
                characteristic,
                bytes,
                BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
            ) == BluetoothGatt.GATT_SUCCESS
        } else {
            @Suppress("DEPRECATION")
            runCatching {
                characteristic.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                characteristic.value = bytes
                g.writeCharacteristic(characteristic)
            }.getOrDefault(false)
        }

        if (!accepted) {
            writeInFlight = false
            fail("Write rejected")
            return
        }
        setStatus(status.copy(lastManeuver = state.maneuver))
        handler.removeCallbacks(writeTimeout)
        handler.postDelayed(writeTimeout, WRITE_TIMEOUT_MS)
    }

    private fun handleStatus(value: ByteArray) {
        val parsed = OrbitProtocol.decodeStatus(value) ?: return
        setStatus(
            status.copy(
                firmware = parsed.firmware,
                batteryPercent = if (parsed.batteryPercent in 0..100) parsed.batteryPercent else null
            )
        )
    }

    @SuppressLint("MissingPermission")
    private fun enableStatusNotifications(g: BluetoothGatt) {
        val characteristic = statusCharacteristic ?: return
        runCatching { g.setCharacteristicNotification(characteristic, true) }
        val descriptor = characteristic.getDescriptor(OrbitProtocol.CCCD_UUID) ?: return
        if (Build.VERSION.SDK_INT >= 33) {
            runCatching {
                g.writeDescriptor(descriptor, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
            }
        } else {
            @Suppress("DEPRECATION")
            runCatching {
                descriptor.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                g.writeDescriptor(descriptor)
            }
        }
    }

    private val stopScanRunnable = Runnable {
        stopScanInternal()
        if (gatt == null && !connecting) {
            setStatus(
                Status(
                    State.IDLE,
                    message = if (scanResults.isEmpty()) "No Orbit display found" else null
                )
            )
        }
    }

    private val reconnect = Runnable {
        if (!started || manualDisconnect) return@Runnable
        if (gatt != null || connecting || scanning) return@Runnable
        autoConnect()
    }

    private val writeTimeout = Runnable {
        if (writeInFlight) {
            writeInFlight = false
            fail("Write timeout")
        }
    }

    private val scanCallback = object : ScanCallback() {
        @SuppressLint("MissingPermission")
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            val name = result.scanRecord?.deviceName
                ?: runCatching { result.device.name }.getOrNull()
            handler.post {
                devices[result.device.address] = Device(name, result.device.address, result.rssi)
                scanResults = devices.values.sortedByDescending { it.rssi }
            }
        }

        override fun onScanFailed(errorCode: Int) {
            handler.post {
                scanning = false
                setStatus(Status(State.ERROR, message = "Scan failed ($errorCode)"))
            }
        }
    }

    private val gattCallback = object : BluetoothGattCallback() {

        @SuppressLint("MissingPermission")
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            handler.post {
                if (g !== gatt) {
                    runCatching { g.close() }
                    return@post
                }
                if (newState == BluetoothProfile.STATE_CONNECTED &&
                    status == BluetoothGatt.GATT_SUCCESS
                ) {
                    connecting = false
                    backoffMs = 1_000L
                    runCatching { g.discoverServices() }
                } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                    connecting = false
                    closeGatt()
                    if (manualDisconnect || !started) {
                        setStatus(Status(State.IDLE))
                    } else {
                        setStatus(Status(State.IDLE, message = "Disconnected, retrying"))
                        scheduleReconnect()
                    }
                } else if (status != BluetoothGatt.GATT_SUCCESS) {
                    fail("GATT error $status")
                }
            }
        }

        @SuppressLint("MissingPermission")
        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            handler.post {
                if (g !== gatt) return@post
                if (status != BluetoothGatt.GATT_SUCCESS) {
                    fail("Service discovery failed ($status)")
                    return@post
                }
                val service = g.getService(OrbitProtocol.SERVICE_UUID)
                if (service == null) {
                    fail("Orbit service missing")
                    return@post
                }
                navCharacteristic = service.getCharacteristic(OrbitProtocol.NAV_UUID)
                statusCharacteristic = service.getCharacteristic(OrbitProtocol.STATUS_UUID)
                if (navCharacteristic == null || statusCharacteristic == null) {
                    fail("Orbit characteristics missing")
                    return@post
                }
                runCatching {
                    g.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH)
                }
                enableStatusNotifications(g)
                setStatus(
                    Status(
                        State.CONNECTED,
                        deviceName = this@BleLink.status.deviceName,
                        address = g.device.address
                    )
                )
                runCatching { g.readCharacteristic(statusCharacteristic) }
                pump()
            }
        }

        override fun onCharacteristicWrite(
            g: BluetoothGatt,
            characteristic: BluetoothGattCharacteristic,
            status: Int
        ) {
            handler.post {
                if (g !== gatt) return@post
                if (characteristic.uuid != OrbitProtocol.NAV_UUID) return@post
                handler.removeCallbacks(writeTimeout)
                writeInFlight = false
                if (status != BluetoothGatt.GATT_SUCCESS) {
                    fail("Write failed ($status)")
                    return@post
                }
                pump()
            }
        }

        override fun onCharacteristicChanged(
            g: BluetoothGatt,
            characteristic: BluetoothGattCharacteristic,
            value: ByteArray
        ) {
            handler.post {
                if (g !== gatt) return@post
                if (characteristic.uuid == OrbitProtocol.STATUS_UUID) handleStatus(value)
            }
        }

        @Suppress("DEPRECATION")
        override fun onCharacteristicChanged(
            g: BluetoothGatt,
            characteristic: BluetoothGattCharacteristic
        ) {
            val value = characteristic.value ?: return
            handler.post {
                if (g !== gatt) return@post
                if (characteristic.uuid == OrbitProtocol.STATUS_UUID) handleStatus(value)
            }
        }
    }
}
