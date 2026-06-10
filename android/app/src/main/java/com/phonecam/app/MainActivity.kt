package com.phonecam.app

import android.Manifest
import android.app.PendingIntent
import android.app.PictureInPictureParams
import android.app.RemoteAction
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.PackageManager
import android.content.res.ColorStateList
import android.content.res.Configuration
import android.graphics.drawable.Icon
import android.os.Build
import android.os.Bundle
import android.os.IBinder
import android.util.Rational
import android.view.View
import android.view.WindowManager
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.camera.view.PreviewView
import androidx.core.content.ContextCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import com.google.android.material.button.MaterialButton
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

class MainActivity : AppCompatActivity() {

    private companion object {
        const val COLOR_NEUTRAL = 0x66000000.toInt() // translucent dark
        const val COLOR_OFF = 0xFFD32F2F.toInt()     // red — muted/off
        const val COLOR_START = 0xFF2E7D32.toInt()   // green — tap to start
        const val COLOR_STOP = 0xFFD32F2F.toInt()    // red — tap to stop
        const val COLOR_ACTIVE = 0xFF1976D2.toInt()  // blue — feature engaged
    }

    private lateinit var previewView: PreviewView
    private lateinit var statusText: TextView
    private lateinit var toggleButton: MaterialButton
    private lateinit var switchButton: MaterialButton
    private lateinit var camButton: MaterialButton
    private lateinit var micButton: MaterialButton
    private lateinit var mirrorButton: MaterialButton

    private var service: StreamingService? = null
    private var statusJob: Job? = null

    private val connection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName, binder: IBinder) {
            val svc = (binder as StreamingService.LocalBinder).service
            service = svc
            svc.attachPreview(previewView.surfaceProvider)
            statusJob?.cancel()
            statusJob = lifecycleScope.launch {
                repeatOnLifecycle(Lifecycle.State.STARTED) {
                    launch { svc.status.collect { statusText.text = it } }
                    launch {
                        svc.videoEnabled.collect { on ->
                            camButton.setIconResource(
                                if (on) R.drawable.ic_videocam else R.drawable.ic_videocam_off
                            )
                            camButton.backgroundTintList =
                                ColorStateList.valueOf(if (on) COLOR_NEUTRAL else COLOR_OFF)
                            // Camera hardware is released while off; hide the stale frame.
                            previewView.visibility = if (on) View.VISIBLE else View.INVISIBLE
                            refreshPipActions()
                        }
                    }
                    launch {
                        svc.audioEnabled.collect { on ->
                            micButton.setIconResource(
                                if (on) R.drawable.ic_mic else R.drawable.ic_mic_off
                            )
                            micButton.backgroundTintList =
                                ColorStateList.valueOf(if (on) COLOR_NEUTRAL else COLOR_OFF)
                            refreshPipActions()
                        }
                    }
                    launch {
                        svc.mirror.collect { on ->
                            mirrorButton.backgroundTintList =
                                ColorStateList.valueOf(if (on) COLOR_ACTIVE else COLOR_NEUTRAL)
                        }
                    }
                }
            }
            updateButtons()
        }

        override fun onServiceDisconnected(name: ComponentName) {
            service = null
        }
    }

    private val permissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { grants ->
            if (grants[Manifest.permission.CAMERA] == true &&
                grants[Manifest.permission.RECORD_AUDIO] == true
            ) {
                startStreaming()
            } else {
                statusText.text = "Camera & microphone permissions are required"
            }
        }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        // SafeArea equivalent: keep controls clear of the system bars (edge-to-edge is
        // enforced on Android 15+). Skipped in PiP, where insets must not shrink the video.
        val root = findViewById<View>(R.id.rootLayout)
        androidx.core.view.ViewCompat.setOnApplyWindowInsetsListener(root) { view, insets ->
            val bars = insets.getInsets(androidx.core.view.WindowInsetsCompat.Type.systemBars())
            if (isInPictureInPictureMode) view.setPadding(0, 0, 0, 0)
            else view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            insets
        }

        previewView = findViewById(R.id.previewView)
        statusText = findViewById(R.id.statusText)
        toggleButton = findViewById(R.id.toggleButton)
        switchButton = findViewById(R.id.switchButton)
        camButton = findViewById(R.id.camButton)
        micButton = findViewById(R.id.micButton)
        mirrorButton = findViewById(R.id.mirrorButton)

        toggleButton.setOnClickListener {
            if (StreamingService.isRunning) stopStreaming() else ensurePermissionsThenStart()
        }
        switchButton.setOnClickListener { service?.switchCamera() }
        camButton.setOnClickListener { service?.let { it.setVideoEnabled(!it.videoEnabled.value) } }
        micButton.setOnClickListener { service?.let { it.setAudioEnabled(!it.audioEnabled.value) } }
        mirrorButton.setOnClickListener { service?.let { it.setMirror(!it.mirror.value) } }
    }

    override fun onStart() {
        super.onStart()
        if (StreamingService.isRunning) {
            bindService(Intent(this, StreamingService::class.java), connection, 0)
        }
        updateButtons()
    }

    override fun onStop() {
        service?.attachPreview(null)
        runCatching { unbindService(connection) }
        service = null
        super.onStop()
    }

    private fun ensurePermissionsThenStart() {
        val needed = mutableListOf(Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO)
        if (Build.VERSION.SDK_INT >= 33) needed.add(Manifest.permission.POST_NOTIFICATIONS)
        val missing = needed.filter {
            ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED
        }
        // POST_NOTIFICATIONS denial shouldn't block streaming; only cam/mic are hard requirements
        if (missing.any { it != Manifest.permission.POST_NOTIFICATIONS }) {
            permissionLauncher.launch(missing.toTypedArray())
        } else {
            startStreaming()
        }
    }

    private fun startStreaming() {
        val intent = Intent(this, StreamingService::class.java).setAction(StreamingService.ACTION_START)
        ContextCompat.startForegroundService(this, intent)
        bindService(Intent(this, StreamingService::class.java), connection, Context.BIND_AUTO_CREATE)
        updateButtons()
    }

    private fun stopStreaming() {
        service?.attachPreview(null)
        runCatching { unbindService(connection) }
        service = null
        statusJob?.cancel()
        startService(Intent(this, StreamingService::class.java).setAction(StreamingService.ACTION_STOP))
        statusText.text = getString(R.string.status_idle)
        updateButtons()
    }

    private fun updateButtons() {
        toggleButton.postDelayed({
            val running = StreamingService.isRunning
            toggleButton.backgroundTintList =
                ColorStateList.valueOf(if (running) COLOR_STOP else COLOR_START)
            toggleButton.contentDescription = getString(
                if (running) R.string.stop_streaming else R.string.start_streaming
            )
        }, 150)
    }

    // ---- Picture-in-Picture: minimize to a floating mini-window while streaming ----

    override fun onUserLeaveHint() {
        super.onUserLeaveHint()
        if (StreamingService.isRunning) {
            runCatching { enterPictureInPictureMode(buildPipParams()) }
        }
    }

    override fun onPictureInPictureModeChanged(isInPip: Boolean, newConfig: Configuration) {
        super.onPictureInPictureModeChanged(isInPip, newConfig)
        // The mini-window only shows the preview; controls live in the PiP actions.
        val visibility = if (isInPip) View.GONE else View.VISIBLE
        statusText.visibility = visibility
        toggleButton.visibility = visibility
        switchButton.visibility = visibility
        camButton.visibility = visibility
        micButton.visibility = visibility
        mirrorButton.visibility = visibility
        findViewById<View>(R.id.rootLayout).requestApplyInsets() // re-evaluate safe area
    }

    private fun refreshPipActions() {
        if (isInPictureInPictureMode) {
            runCatching { setPictureInPictureParams(buildPipParams()) }
        }
    }

    private fun buildPipParams(): PictureInPictureParams {
        val videoOn = service?.videoEnabled?.value ?: true
        val audioOn = service?.audioEnabled?.value ?: true

        fun action(requestCode: Int, serviceAction: String, icon: Int, title: String) =
            RemoteAction(
                Icon.createWithResource(this, icon), title, title,
                PendingIntent.getService(
                    this, requestCode,
                    Intent(this, StreamingService::class.java).setAction(serviceAction),
                    PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
                )
            )

        // Icons reflect the CURRENT state (slash = off), like Teams; tapping toggles.
        return PictureInPictureParams.Builder()
            .setAspectRatio(Rational(16, 9))
            .setActions(
                listOf(
                    action(
                        1, StreamingService.ACTION_TOGGLE_VIDEO,
                        if (videoOn) R.drawable.ic_videocam else R.drawable.ic_videocam_off,
                        getString(if (videoOn) R.string.notif_cam_off else R.string.notif_cam_on)
                    ),
                    action(
                        2, StreamingService.ACTION_TOGGLE_AUDIO,
                        if (audioOn) R.drawable.ic_mic else R.drawable.ic_mic_off,
                        getString(if (audioOn) R.string.notif_mic_off else R.string.notif_mic_on)
                    )
                )
            )
            .build()
    }
}
