package com.phonecam.app

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Binder
import android.os.Build
import android.os.IBinder
import androidx.camera.core.Preview
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.lifecycle.LifecycleService
import com.phonecam.app.stream.AudioCapture
import com.phonecam.app.stream.CameraPipeline
import com.phonecam.app.stream.NsdAdvertiser
import com.phonecam.app.stream.Packet
import com.phonecam.app.stream.Protocol
import com.phonecam.app.stream.StreamServer
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import org.json.JSONObject
import java.net.Inet4Address
import java.net.NetworkInterface

/**
 * Foreground service that owns the whole phone-side pipeline:
 * camera → encoder → TCP server, plus mic capture and mDNS advertising.
 */
class StreamingService : LifecycleService() {

    companion object {
        const val ACTION_START = "com.phonecam.app.START"
        const val ACTION_STOP = "com.phonecam.app.STOP"
        const val ACTION_TOGGLE_VIDEO = "com.phonecam.app.TOGGLE_VIDEO"
        const val ACTION_TOGGLE_AUDIO = "com.phonecam.app.TOGGLE_AUDIO"
        private const val CHANNEL_ID = "streaming"
        private const val NOTIFICATION_ID = 1

        @Volatile var isRunning = false
            private set
    }

    inner class LocalBinder : Binder() {
        val service: StreamingService get() = this@StreamingService
    }

    private val binder = LocalBinder()
    private val _status = MutableStateFlow("Idle")
    val status: StateFlow<String> = _status
    private val _videoEnabled = MutableStateFlow(true)
    val videoEnabled: StateFlow<Boolean> = _videoEnabled
    private val _audioEnabled = MutableStateFlow(true)
    val audioEnabled: StateFlow<Boolean> = _audioEnabled
    private val _mirror = MutableStateFlow(false)
    val mirror: StateFlow<Boolean> = _mirror

    private var server: StreamServer? = null
    private var pipeline: CameraPipeline? = null
    private var audio: AudioCapture? = null
    private var nsd: NsdAdvertiser? = null

    // Cached so each new client gets the current format before any frames.
    @Volatile private var cachedCsd: ByteArray? = null
    @Volatile private var videoWidth = 0
    @Volatile private var videoHeight = 0
    @Volatile private var videoFps = 0
    @Volatile private var zoomRatio = 1f
    @Volatile private var zoomMax = 1f
    @Volatile private var torchOn = false

    override fun onBind(intent: Intent): IBinder {
        super.onBind(intent)
        return binder
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        super.onStartCommand(intent, flags, startId)
        when (intent?.action) {
            ACTION_START -> startPipeline()
            ACTION_STOP -> stopPipeline()
            ACTION_TOGGLE_VIDEO -> setVideoEnabled(!_videoEnabled.value)
            ACTION_TOGGLE_AUDIO -> setAudioEnabled(!_audioEnabled.value)
        }
        return START_NOT_STICKY
    }

    private fun startPipeline() {
        if (isRunning) return
        isRunning = true

        startInForeground()

        val serverListener = object : StreamServer.Listener {
            override fun onClientConnected() {
                sendStreamConfig()
                cachedCsd?.let { server?.send(Packet(Protocol.TYPE_VIDEO_CSD, 0, 0, it)) }
                pipeline?.requestKeyframe()
                sendStateEvent()
                updateStatus()
            }

            override fun onClientDisconnected() = updateStatus()

            override fun onNeedKeyframe() {
                pipeline?.requestKeyframe()
            }

            override fun onControl(command: JSONObject) {
                when (command.optString("cmd")) {
                    "requestKeyframe" -> pipeline?.requestKeyframe()
                    "switchCamera" -> switchCamera()
                    "setVideo" -> setVideoEnabled(command.optBoolean("on", true))
                    "setAudio" -> setAudioEnabled(command.optBoolean("on", true))
                    "setZoom" -> pipeline?.setZoom(command.optDouble("ratio", 1.0).toFloat())
                    "setTorch" -> pipeline?.setTorch(command.optBoolean("on", false))
                    "setQuality" -> pipeline?.setQuality(
                        command.optInt("height", 720),
                        command.optInt("bitrate", 4_000_000)
                    )
                }
            }
        }

        val pipelineListener = object : CameraPipeline.Listener {
            override fun onVideoFormat(width: Int, height: Int, fps: Int) {
                videoWidth = width; videoHeight = height; videoFps = fps
                cachedCsd = null // stale for the new format; encoder emits fresh CSD next
                if (server?.hasClient == true) sendStreamConfig()
            }

            override fun onCameraState(zoom: Float, max: Float, torch: Boolean) {
                zoomRatio = zoom; zoomMax = max; torchOn = torch
                if (server?.hasClient == true) sendStateEvent()
            }

            override fun onCodecConfig(csd: ByteArray) {
                cachedCsd = csd
                server?.send(Packet(Protocol.TYPE_VIDEO_CSD, 0, 0, csd))
            }

            override fun onEncodedFrame(data: ByteArray, ptsMicros: Long, keyframe: Boolean) {
                if (!_videoEnabled.value) return
                var flags = if (keyframe) Protocol.FLAG_KEYFRAME.toInt() else 0
                if (_mirror.value) flags = flags or Protocol.FLAG_MIRROR.toInt()
                val rotation = (pipeline?.rotationDegrees ?: 0).toShort()
                server?.send(
                    Packet(Protocol.TYPE_VIDEO_FRAME, flags.toByte(), ptsMicros, data, rotation)
                )
            }
        }

        server = StreamServer(listener = serverListener).also { it.start() }
        pipeline = CameraPipeline(this, this, pipelineListener).also { it.start() }
        audio = AudioCapture(object : AudioCapture.Listener {
            override fun onAudioChunk(pcm: ByteArray, ptsMicros: Long) {
                if (!_audioEnabled.value) return
                server?.send(Packet(Protocol.TYPE_AUDIO_FRAME, 0, ptsMicros, pcm))
            }
        }).also { it.start() }
        nsd = NsdAdvertiser(this).also { it.register(Protocol.PORT) }

        updateStatus()
    }

    private fun stopPipeline() {
        if (!isRunning) return
        isRunning = false
        nsd?.unregister(); nsd = null
        audio?.stop(); audio = null
        pipeline?.stop(); pipeline = null
        server?.stop(); server = null
        _status.value = "Idle"
        ServiceCompat.stopForeground(this, ServiceCompat.STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    fun attachPreview(provider: Preview.SurfaceProvider?) {
        pipeline?.attachPreview(provider)
    }

    fun switchCamera() {
        pipeline?.switchCamera()
    }

    fun setVideoEnabled(on: Boolean) {
        if (_videoEnabled.value == on) return
        _videoEnabled.value = on
        // Fully release the camera hardware when off — battery, privacy LED, etc.
        // On re-enable a fresh encoder is created, which re-emits CSD + config.
        pipeline?.setEnabled(on)
        sendStateEvent()
        updateNotification()
    }

    fun setAudioEnabled(on: Boolean) {
        if (_audioEnabled.value == on) return
        _audioEnabled.value = on
        if (on) audio?.start() else audio?.stop()
        sendStateEvent()
        updateNotification()
    }

    fun setMirror(on: Boolean) {
        _mirror.value = on
    }

    private fun sendStateEvent() {
        val json = JSONObject()
            .put("event", "state")
            .put("video", _videoEnabled.value)
            .put("audio", _audioEnabled.value)
            .put("zoom", zoomRatio.toDouble())
            .put("zoomMax", zoomMax.toDouble())
            .put("torch", torchOn)
        server?.send(
            Packet(Protocol.TYPE_CONTROL, 0, 0, json.toString().toByteArray(Charsets.UTF_8))
        )
    }

    private fun sendStreamConfig() {
        if (videoWidth == 0) return // no frame seen yet; onVideoFormat will resend
        val json = JSONObject()
            .put("videoWidth", videoWidth)
            .put("videoHeight", videoHeight)
            .put("videoFps", videoFps)
            .put("videoCodec", "h264")
            .put("audioSampleRate", AudioCapture.SAMPLE_RATE)
            .put("audioChannels", AudioCapture.CHANNELS)
            .put("audioFormat", "s16le")
            .put("deviceName", Build.MODEL)
        server?.send(
            Packet(Protocol.TYPE_STREAM_CONFIG, 0, 0, json.toString().toByteArray(Charsets.UTF_8))
        )
    }

    private fun updateStatus() {
        val ips = localIpAddresses()
        val client = if (server?.hasClient == true) "client connected" else "waiting for client"
        _status.value = if (ips.isEmpty()) {
            "No network — enable USB tethering or hotspot — $client"
        } else {
            ips.joinToString(" / ") { "$it:${Protocol.PORT}" } + " — $client"
        }
        updateNotification() // notification mirrors the status line
    }

    /** Every connectable IPv4 — WiFi, USB-tether (rndis), and hotspot interfaces alike. */
    private fun localIpAddresses(): List<String> = runCatching {
        NetworkInterface.getNetworkInterfaces().asSequence()
            .filter { it.isUp && !it.isLoopback }
            .flatMap { it.inetAddresses.asSequence() }
            .filterIsInstance<Inet4Address>()
            .filter { !it.isLinkLocalAddress }
            .mapNotNull { it.hostAddress }
            .toList()
    }.getOrDefault(emptyList())

    private fun servicePendingIntent(requestCode: Int, action: String): PendingIntent =
        PendingIntent.getService(
            this, requestCode,
            Intent(this, StreamingService::class.java).setAction(action),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )

    private fun buildNotification(): Notification {
        val contentIntent = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE
        )
        // Action labels name the action the tap performs, not the current state.
        val camLabel = getString(
            if (_videoEnabled.value) R.string.notif_cam_off else R.string.notif_cam_on
        )
        val micLabel = getString(
            if (_audioEnabled.value) R.string.notif_mic_off else R.string.notif_mic_on
        )
        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_videocam)
            .setContentTitle(getString(R.string.notification_title))
            .setContentText(_status.value)
            .setContentIntent(contentIntent)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .addAction(0, camLabel, servicePendingIntent(1, ACTION_TOGGLE_VIDEO))
            .addAction(0, micLabel, servicePendingIntent(2, ACTION_TOGGLE_AUDIO))
            .addAction(0, getString(R.string.notif_stop), servicePendingIntent(3, ACTION_STOP))
            .build()
    }

    private fun updateNotification() {
        if (!isRunning) return
        val manager = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        manager.notify(NOTIFICATION_ID, buildNotification())
    }

    private fun startInForeground() {
        val manager = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        if (Build.VERSION.SDK_INT >= 26) {
            manager.createNotificationChannel(
                NotificationChannel(
                    CHANNEL_ID,
                    getString(R.string.notification_channel),
                    NotificationManager.IMPORTANCE_LOW
                )
            )
        }
        ServiceCompat.startForeground(
            this, NOTIFICATION_ID, buildNotification(),
            ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA or ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE
        )
    }

    override fun onDestroy() {
        stopPipeline()
        super.onDestroy()
    }
}
