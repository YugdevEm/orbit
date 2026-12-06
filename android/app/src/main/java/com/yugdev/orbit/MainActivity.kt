package com.yugdev.orbit

import android.Manifest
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
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.NotificationManagerCompat
import androidx.core.content.ContextCompat
import androidx.core.content.FileProvider
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import androidx.recyclerview.widget.LinearLayoutManager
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
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { }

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
        }
    }

    override fun onResume() {
        super.onResume()
        LoggerService.requestRebind(this)
        handler.post(refreshTask)
    }

    override fun onPause() {
        handler.removeCallbacks(refreshTask)
        super.onPause()
    }

    override fun onDestroy() {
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
