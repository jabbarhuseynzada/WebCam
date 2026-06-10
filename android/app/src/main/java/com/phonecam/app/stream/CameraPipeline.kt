package com.phonecam.app.stream

import android.content.Context
import android.util.Log
import android.util.Size
import androidx.camera.core.CameraSelector
import androidx.camera.core.ImageAnalysis
import androidx.camera.core.Preview
import androidx.camera.core.resolutionselector.ResolutionSelector
import androidx.camera.core.resolutionselector.ResolutionStrategy
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.core.content.ContextCompat
import androidx.lifecycle.LifecycleOwner
import java.util.concurrent.Executors

/**
 * Binds CameraX (Preview for the UI + ImageAnalysis for encoding) and owns the
 * [VideoEncoder]. The encoder is created lazily from the first analysis frame because the
 * camera may not honor the requested resolution exactly.
 */
class CameraPipeline(
    private val context: Context,
    private val lifecycleOwner: LifecycleOwner,
    private val listener: Listener,
) {
    interface Listener : VideoEncoder.Listener {
        /** Fired whenever the encoder is (re)created — i.e. the output format is known. */
        fun onVideoFormat(width: Int, height: Int, fps: Int)

        /** Zoom/torch capability + state, on bind and on every change. */
        fun onCameraState(zoomRatio: Float, zoomMax: Float, torchOn: Boolean)
    }

    private companion object {
        const val TAG = "CameraPipeline"
        const val TARGET_FPS = 30
    }

    private val analysisExecutor = Executors.newSingleThreadExecutor()
    private var cameraProvider: ProcessCameraProvider? = null
    private var preview: Preview? = null
    @Volatile private var encoder: VideoEncoder? = null
    private var camera: androidx.camera.core.Camera? = null
    private var lensFacing = CameraSelector.LENS_FACING_BACK
    @Volatile private var enabled = true
    @Volatile private var targetHeight = 720
    @Volatile private var bitrate = 4_000_000

    // Bumped on every (re)bind, on the main thread. The analyzer captures the value it
    // was bound with and drops frames once it goes stale — otherwise an in-flight frame
    // from the old binding can recreate the encoder at the old resolution right after a
    // quality switch or camera flip.
    @Volatile private var bindGeneration = 0

    /** Clockwise rotation that makes the latest frames upright, given how the phone is held. */
    @Volatile var rotationDegrees: Int = 0
        private set

    @Volatile private var surfaceProvider: Preview.SurfaceProvider? = null

    fun start() {
        val future = ProcessCameraProvider.getInstance(context)
        future.addListener({
            cameraProvider = future.get()
            bind()
        }, ContextCompat.getMainExecutor(context))
    }

    fun attachPreview(provider: Preview.SurfaceProvider?) {
        surfaceProvider = provider
        ContextCompat.getMainExecutor(context).execute { preview?.setSurfaceProvider(provider) }
    }

    fun switchCamera() {
        lensFacing = if (lensFacing == CameraSelector.LENS_FACING_BACK)
            CameraSelector.LENS_FACING_FRONT else CameraSelector.LENS_FACING_BACK
        if (!enabled) return // applied on next enable
        ContextCompat.getMainExecutor(context).execute {
            releaseEncoder() // resolution may change; recreate from the next frame
            bind()
        }
    }

    /** Off = camera hardware fully released (no preview, no battery drain), not just muted. */
    fun setEnabled(on: Boolean) {
        if (enabled == on) return
        enabled = on
        ContextCompat.getMainExecutor(context).execute {
            if (on) {
                bind()
            } else {
                cameraProvider?.unbindAll()
                bindGeneration += 1 // invalidate in-flight analyzer frames
                releaseEncoder()
            }
        }
    }

    fun requestKeyframe() {
        encoder?.requestKeyframe()
    }

    fun setZoom(ratio: Float) {
        ContextCompat.getMainExecutor(context).execute {
            val cam = camera ?: return@execute
            val max = cam.cameraInfo.zoomState.value?.maxZoomRatio ?: 1f
            cam.cameraControl.setZoomRatio(ratio.coerceIn(1f, max))
        }
    }

    fun setTorch(on: Boolean) {
        ContextCompat.getMainExecutor(context).execute {
            camera?.cameraControl?.enableTorch(on)
        }
    }

    /** Quality preset: target short side + encoder bitrate. Restarts the capture path. */
    fun setQuality(height: Int, newBitrate: Int) {
        targetHeight = height.coerceIn(240, 2160)
        bitrate = newBitrate.coerceIn(250_000, 30_000_000)
        if (!enabled) return
        ContextCompat.getMainExecutor(context).execute {
            releaseEncoder() // new format; encoder recreated from the next frame
            bind()
        }
    }

    private fun notifyCameraState() {
        val cam = camera ?: return
        val zoom = cam.cameraInfo.zoomState.value
        val torch = cam.cameraInfo.torchState.value == androidx.camera.core.TorchState.ON
        listener.onCameraState(zoom?.zoomRatio ?: 1f, zoom?.maxZoomRatio ?: 1f, torch)
    }

    private fun bind() {
        val provider = cameraProvider ?: return
        provider.unbindAll()
        bindGeneration += 1
        val generation = bindGeneration
        if (!enabled) return

        val previewUseCase = Preview.Builder().build().also {
            it.setSurfaceProvider(surfaceProvider)
        }
        preview = previewUseCase

        val analysis = ImageAnalysis.Builder()
            .setResolutionSelector(
                ResolutionSelector.Builder()
                    .setResolutionStrategy(
                        ResolutionStrategy(
                            Size(targetHeight * 16 / 9, targetHeight),
                            ResolutionStrategy.FALLBACK_RULE_CLOSEST_LOWER_THEN_HIGHER
                        )
                    )
                    .build()
            )
            .setBackpressureStrategy(ImageAnalysis.STRATEGY_KEEP_ONLY_LATEST)
            .setOutputImageFormat(ImageAnalysis.OUTPUT_IMAGE_FORMAT_YUV_420_888)
            .build()

        analysis.setAnalyzer(analysisExecutor) { image ->
            try {
                if (generation != bindGeneration) return@setAnalyzer // stale binding
                // Follow the current display rotation so rotationDegrees stays correct
                // as the user turns the phone (the activity is not recreated).
                displayRotation()?.let { if (analysis.targetRotation != it) analysis.targetRotation = it }
                rotationDegrees = image.imageInfo.rotationDegrees
                val enc = encoder ?: createEncoder(image.width, image.height)
                enc.encode(image, System.nanoTime() / 1000)
            } finally {
                image.close()
            }
        }

        val selector = CameraSelector.Builder().requireLensFacing(lensFacing).build()
        try {
            val cam = provider.bindToLifecycle(lifecycleOwner, selector, previewUseCase, analysis)
            camera = cam
            // LiveData observers keep desktop-side zoom/torch state in sync.
            cam.cameraInfo.zoomState.observe(lifecycleOwner) { notifyCameraState() }
            cam.cameraInfo.torchState.observe(lifecycleOwner) { notifyCameraState() }
        } catch (e: Exception) {
            Log.e(TAG, "bindToLifecycle failed", e)
        }
    }

    private fun createEncoder(width: Int, height: Int): VideoEncoder {
        val enc = VideoEncoder(width, height, TARGET_FPS, bitrate, listener)
        enc.start()
        encoder = enc
        listener.onVideoFormat(width, height, TARGET_FPS)
        return enc
    }

    private fun releaseEncoder() {
        encoder?.release()
        encoder = null
    }

    private fun displayRotation(): Int? {
        val dm = context.getSystemService(Context.DISPLAY_SERVICE) as? android.hardware.display.DisplayManager
        return dm?.getDisplay(android.view.Display.DEFAULT_DISPLAY)?.rotation
    }

    fun stop() {
        ContextCompat.getMainExecutor(context).execute {
            cameraProvider?.unbindAll()
            bindGeneration += 1 // invalidate in-flight analyzer frames
            releaseEncoder()
        }
        analysisExecutor.shutdown()
    }
}
