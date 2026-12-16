package com.yugdev.orbit

import android.Manifest
import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothManager
import android.content.ComponentName
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.provider.Settings
import android.view.View
import android.widget.Toast
import androidx.activity.SystemBarStyle
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.NotificationManagerCompat
import androidx.core.content.ContextCompat
import androidx.core.content.FileProvider
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import androidx.recyclerview.widget.LinearLayoutManager
import com.yugdev.orbit.ble.BleLink
import com.yugdev.orbit.call.CallController
import com.yugdev.orbit.call.CallMonitor
import com.yugdev.orbit.capture.LogStore
import com.yugdev.orbit.databinding.ActivityMainBinding
import com.yugdev.orbit.ui.LogAdapter
import java.util.concurrent.Executors

class MainActivity : AppCompatActivity() {

    private lateinit var binding: ActivityMainBinding
    private val adapter = LogAdapter()
    private val handler = Handler(Looper.getMainLooper())
    private val io = Executors.newSingleThreadExecutor()
    private var lastVersion = -1

    private val notificationPermission =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) {
            requestCallPermissionsIfNeeded()
        }

    private val callPermissions =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { grants ->
            if (grants.values.any { it }) BleLink.start(this)
        }

    private var pickerShown = false

    private val blePermission =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { grants ->
            if (grants.values.all { it }) {
                pickerShown = false
                BleLink.beginScan(this)
            } else {
                Toast.makeText(this, R.string.display_state_permission, Toast.LENGTH_LONG).show()
            }
        }

    private val refreshTask = object : Runnable {
        override fun run() {
            refreshUi()
            handler.postDelayed(this, 750L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge(
            statusBarStyle = SystemBarStyle.dark(Color.TRANSPARENT),
            navigationBarStyle = SystemBarStyle.dark(Color.TRANSPARENT)
        )
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)
        applySystemBarInsets()

        binding.list.layoutManager = LinearLayoutManager(this)
        binding.list.adapter = adapter

        binding.btnAccess.setOnClickListener { openNotificationAccessSettings() }
        binding.btnBattery.setOnClickListener { requestBatteryExemption() }
        binding.btnRecord.setOnClickListener { toggleRecording() }
        binding.btnShare.setOnClickListener { shareLog() }
        binding.btnDisplay.setOnClickListener { onDisplayButton() }

        binding.switchAudio.isChecked = LogStore.isAudioKeepAlive(this)
        binding.switchAudio.setOnCheckedChangeListener { _, checked ->
            LogStore.setAudioKeepAlive(this, checked)
        }

        if (Build.VERSION.SDK_INT >= 33 &&
            ContextCompat.checkSelfPermission(
                this,
                Manifest.permission.POST_NOTIFICATIONS
            ) != PackageManager.PERMISSION_GRANTED
        ) {
            notificationPermission.launch(Manifest.permission.POST_NOTIFICATIONS)
        } else {
            requestCallPermissionsIfNeeded()
        }

        if (BleLink.hasPermissions(this)) {
            BleLink.start(this)
        }
    }

    private fun requestCallPermissionsIfNeeded() {
        val missing = buildList {
            if (!CallMonitor.hasPermission(this@MainActivity)) {
                add(Manifest.permission.READ_PHONE_STATE)
            }
            if (!CallController.hasDropPermission(this@MainActivity)) {
                add(Manifest.permission.ANSWER_PHONE_CALLS)
            }
        }
        if (missing.isNotEmpty()) callPermissions.launch(missing.toTypedArray())
    }

    override fun onResume() {
        super.onResume()
        LoggerService.requestRebind(this)
        if (BleLink.hasPermissions(this)) BleLink.start(this)
        handler.post(refreshTask)
    }

    override fun onPause() {
        handler.removeCallbacks(refreshTask)
        super.onPause()
    }

    override fun onDestroy() {
        if (!LogStore.isRecording(this)) BleLink.stop()
        io.shutdown()
        super.onDestroy()
    }

    private fun applySystemBarInsets() {
        val baseLeft = binding.root.paddingLeft
        val baseTop = binding.root.paddingTop
        val baseRight = binding.root.paddingRight
        val baseBottom = binding.root.paddingBottom
        ViewCompat.setOnApplyWindowInsetsListener(binding.root) { view, insets ->
            val bars = insets.getInsets(
                WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout()
            )
            view.updatePadding(
                left = baseLeft + bars.left,
                top = baseTop + bars.top,
                right = baseRight + bars.right,
                bottom = baseBottom + bars.bottom
            )
            insets
        }
    }

    private fun refreshUi() {
        val access = hasNotificationAccess()
        binding.statusAccess.text = getString(
            if (access) R.string.access_granted else R.string.access_missing
        )
        binding.btnAccess.text = getString(
            if (access) R.string.access_open else R.string.access_enable
        )

        val unrestricted = isIgnoringBatteryOptimizations()
        binding.statusBattery.text = getString(
            if (unrestricted) R.string.battery_unrestricted else R.string.battery_restricted
        )
        binding.btnBattery.isEnabled = !unrestricted

        val recording = LogStore.isRecording(this)
        binding.btnRecord.text = getString(
            if (recording) R.string.stop_recording else R.string.start_recording
        )

        val session = LogStore.sessionId(this)
        val count = LogStore.recordCount
        binding.tvSession.text = when {
            recording && session != null -> getString(R.string.session_active, session, count)
            session != null -> getString(R.string.session_last, session, count)
            else -> getString(R.string.session_none)
        }

        if (LogStore.version != lastVersion) {
            lastVersion = LogStore.version
            adapter.submit(LogStore.recentSnapshot())
            binding.tvEmpty.visibility = if (adapter.itemCount == 0) View.VISIBLE else View.GONE
        }
        binding.tvCount.text = getString(R.string.record_count, count)

        updateDisplayUi()
        maybeShowPicker()
    }

    private fun updateDisplayUi() {
        val display = BleLink.status
        val name = display.deviceName ?: display.address
            ?: getString(R.string.display_default_name)

        binding.statusDisplay.text = when (display.state) {
            BleLink.State.STOPPED -> getString(R.string.display_state_idle)
            BleLink.State.BLUETOOTH_OFF -> getString(R.string.display_state_off)
            BleLink.State.NO_PERMISSION -> getString(R.string.display_state_permission)
            BleLink.State.IDLE -> display.message ?: getString(R.string.display_state_idle)
            BleLink.State.SCANNING -> getString(R.string.display_state_scanning)
            BleLink.State.CONNECTING -> getString(R.string.display_state_connecting, name)
            BleLink.State.CONNECTED -> getString(R.string.display_state_connected, name)
            BleLink.State.ERROR -> getString(
                R.string.display_state_error,
                display.message ?: "error"
            )
        }

        val details = buildList {
            display.firmware?.let { firmware ->
                val battery = display.batteryPercent
                add(
                    if (battery != null) {
                        getString(R.string.display_firmware, firmware, battery)
                    } else {
                        getString(R.string.display_firmware_unknown, firmware)
                    }
                )
            }
            display.lastManeuver?.let { add(getString(R.string.display_last, it.label)) }
        }
        binding.tvDisplayDetail.text = details.joinToString(" · ")
        binding.tvDisplayDetail.visibility = if (details.isEmpty()) View.GONE else View.VISIBLE

        binding.btnDisplay.text = getString(
            when (display.state) {
                BleLink.State.CONNECTED -> R.string.display_disconnect
                BleLink.State.SCANNING -> R.string.display_stop_scan
                else -> R.string.display_find
            }
        )
    }

    private fun maybeShowPicker() {
        if (pickerShown) return
        val display = BleLink.status
        if (display.state != BleLink.State.SCANNING && display.state != BleLink.State.IDLE) return
        val results = BleLink.scanResults
        if (results.isEmpty()) return

        pickerShown = true
        val labels = results.map { device ->
            getString(
                R.string.display_pick_item,
                device.name ?: getString(R.string.display_default_name),
                device.address,
                device.rssi
            )
        }.toTypedArray()

        AlertDialog.Builder(this)
            .setTitle(R.string.display_pick_title)
            .setItems(labels) { _, which ->
                val device = results[which]
                BleLink.connect(device.address, device.name)
            }
            .setNegativeButton(android.R.string.cancel, null)
            .setNeutralButton(R.string.display_scan_rescan) { _, _ ->
                pickerShown = false
                BleLink.beginScan(this)
            }
            .show()
    }

    private fun onDisplayButton() {
        val display = BleLink.status
        when {
            display.state == BleLink.State.CONNECTED -> BleLink.disconnect(forget = false)
            display.state == BleLink.State.SCANNING -> {
                pickerShown = false
                BleLink.stopScan()
            }
            !BleLink.hasPermissions(this) -> blePermission.launch(BleLink.requiredPermissions())
            !isBluetoothEnabled() -> {
                runCatching {
                    startActivity(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE))
                }.onFailure {
                    Toast.makeText(this, R.string.display_state_off, Toast.LENGTH_LONG).show()
                }
            }
            else -> {
                pickerShown = false
                BleLink.beginScan(this)
            }
        }
    }

    @SuppressLint("MissingPermission")
    private fun isBluetoothEnabled(): Boolean {
        val manager = getSystemService(BluetoothManager::class.java) ?: return false
        return runCatching { manager.adapter?.isEnabled == true }.getOrDefault(false)
    }

    private fun toggleRecording() {
        if (LogStore.isRecording(this)) {
            startService(
                Intent(this, RecordingService::class.java)
                    .setAction(RecordingService.ACTION_STOP)
            )
            return
        }
        if (!hasNotificationAccess()) {
            Toast.makeText(this, R.string.access_needed_toast, Toast.LENGTH_LONG).show()
            openNotificationAccessSettings()
            return
        }
        ContextCompat.startForegroundService(
            this,
            Intent(this, RecordingService::class.java)
                .setAction(RecordingService.ACTION_START)
        )
    }

    private fun shareLog() {
        val session = LogStore.sessionId(this)
        if (session == null) {
            Toast.makeText(this, R.string.nothing_to_share, Toast.LENGTH_SHORT).show()
            return
        }
        binding.btnShare.isEnabled = false
        io.execute {
            val zip = runCatching { LogStore.exportZip(this, session) }.getOrNull()
            runOnUiThread {
                binding.btnShare.isEnabled = true
                if (zip == null) {
                    Toast.makeText(this, R.string.nothing_to_share, Toast.LENGTH_SHORT).show()
                    return@runOnUiThread
                }
                val uri = FileProvider.getUriForFile(
                    this,
                    "$packageName.fileprovider",
                    zip
                )
                val send = Intent(Intent.ACTION_SEND).apply {
                    type = "application/zip"
                    putExtra(Intent.EXTRA_STREAM, uri)
                    putExtra(Intent.EXTRA_SUBJECT, "Orbit capture $session")
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                }
                startActivity(Intent.createChooser(send, getString(R.string.share_log)))
            }
        }
    }

    private fun hasNotificationAccess(): Boolean =
        NotificationManagerCompat.getEnabledListenerPackages(this).contains(packageName)

    private fun openNotificationAccessSettings() {
        val component = ComponentName(this, LoggerService::class.java)
        val intent = if (Build.VERSION.SDK_INT >= 30) {
            Intent(Settings.ACTION_NOTIFICATION_LISTENER_DETAIL_SETTINGS).apply {
                putExtra(
                    "android.provider.extra.NOTIFICATION_LISTENER_COMPONENT_NAME",
                    component.flattenToString()
                )
            }
        } else {
            Intent(Settings.ACTION_NOTIFICATION_LISTENER_SETTINGS)
        }
        runCatching { startActivity(intent) }.onFailure {
            startActivity(Intent(Settings.ACTION_NOTIFICATION_LISTENER_SETTINGS))
        }
    }

    private fun isIgnoringBatteryOptimizations(): Boolean {
        val pm = getSystemService(PowerManager::class.java) ?: return false
        return pm.isIgnoringBatteryOptimizations(packageName)
    }

    private fun requestBatteryExemption() {
        val intent = Intent(
            Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS,
            Uri.parse("package:$packageName")
        )
        runCatching { startActivity(intent) }.onFailure {
            startActivity(Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS))
        }
    }
}
