package com.phonecam.app.stream

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import androidx.camera.core.ImageProxy
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Hardware H.264 encoder. Input: YUV_420_888 ImageProxy frames copied into the codec's
 * flexible-YUV input images. Output: Annex-B access units via [Listener].
 */
class VideoEncoder(
    val width: Int,
    val height: Int,
    private val fps: Int,
    bitrate: Int,
    private val listener: Listener,
) {
    interface Listener {
        /** SPS+PPS, Annex-B. Cached by the caller and re-sent to each new client. */
        fun onCodecConfig(csd: ByteArray)
        fun onEncodedFrame(data: ByteArray, ptsMicros: Long, keyframe: Boolean)
    }

    private companion object {
        const val TAG = "VideoEncoder"
        const val MIME = MediaFormat.MIMETYPE_VIDEO_AVC
    }

    private val codec: MediaCodec = MediaCodec.createEncoderByType(MIME)
    private val callbackThread = HandlerThread("pc-encoder").apply { start() }
    private val freeInputBuffers = ConcurrentLinkedQueue<Int>()
    private val running = AtomicBoolean(false)

    // Serializes codec use against release(): encode() copies into the codec's native
    // input buffers, and releasing the codec mid-copy is a native use-after-free crash.
    private val codecLock = Any()

    init {
        val format = MediaFormat.createVideoFormat(MIME, width, height).apply {
            setInteger(
                MediaFormat.KEY_COLOR_FORMAT,
                MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Flexible
            )
            setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
            setInteger(MediaFormat.KEY_FRAME_RATE, fps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2)
            setInteger(
                MediaFormat.KEY_BITRATE_MODE,
                MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR
            )
        }
        codec.setCallback(object : MediaCodec.Callback() {
            override fun onInputBufferAvailable(c: MediaCodec, index: Int) {
                freeInputBuffers.add(index)
            }

            override fun onOutputBufferAvailable(c: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
                // The whole body is guarded: stop()/release() can race this callback, and
                // getOutputBuffer/get then throw IllegalStateException — which must not
                // kill the callback thread (and with it the app).
                try {
                    val buffer = c.getOutputBuffer(index) ?: return
                    val data = ByteArray(info.size)
                    buffer.position(info.offset)
                    buffer.get(data)
                    if (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0) {
                        listener.onCodecConfig(data)
                    } else if (info.size > 0) {
                        val key = info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME != 0
                        listener.onEncodedFrame(data, info.presentationTimeUs, key)
                    }
                } catch (e: Exception) {
                    if (running.get()) Log.e(TAG, "output buffer failed", e)
                } finally {
                    runCatching { c.releaseOutputBuffer(index, false) }
                }
            }

            override fun onError(c: MediaCodec, e: MediaCodec.CodecException) {
                Log.e(TAG, "codec error", e)
            }

            override fun onOutputFormatChanged(c: MediaCodec, format: MediaFormat) {
                Log.i(TAG, "output format: $format")
            }
        }, Handler(callbackThread.looper))
        codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
    }

    fun start() {
        if (running.compareAndSet(false, true)) codec.start()
    }

    fun requestKeyframe() {
        synchronized(codecLock) {
            if (!running.get()) return
            runCatching {
                codec.setParameters(Bundle().apply {
                    putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0)
                })
            }
        }
    }

    /**
     * Copies one camera frame into the encoder. Drops the frame when the codec has no free
     * input buffer (encoder slower than camera) — preferable to backpressuring the camera.
     */
    fun encode(image: ImageProxy, ptsMicros: Long) {
        synchronized(codecLock) {
            if (!running.get()) return
            val index = freeInputBuffers.poll() ?: return
            try {
                val codecImage = codec.getInputImage(index) ?: run {
                    codec.queueInputBuffer(index, 0, 0, ptsMicros, 0)
                    return
                }
                copyYuv(image, codecImage)
                // Flexible YUV size for the configured resolution; the codec computes the
                // actual byte count from the format, so pass the nominal size.
                val size = width * height * 3 / 2
                codec.queueInputBuffer(index, 0, size, ptsMicros, 0)
            } catch (e: Exception) {
                Log.e(TAG, "encode failed", e)
                runCatching { codec.queueInputBuffer(index, 0, 0, ptsMicros, 0) }
            }
        }
    }

    /** Plane-by-plane copy honoring row/pixel strides on both sides. */
    private fun copyYuv(src: ImageProxy, dst: android.media.Image) {
        val w = minOf(src.width, dst.width)
        val h = minOf(src.height, dst.height)
        for (plane in 0 until 3) {
            val sp = src.planes[plane]
            val dp = dst.planes[plane]
            val planeW = if (plane == 0) w else w / 2
            val planeH = if (plane == 0) h else h / 2
            val srcBuf = sp.buffer
            val dstBuf = dp.buffer
            val row = ByteArray(planeW)
            for (y in 0 until planeH) {
                val srcRowStart = y * sp.rowStride
                val dstRowStart = y * dp.rowStride
                if (sp.pixelStride == 1 && dp.pixelStride == 1) {
                    srcBuf.position(srcRowStart)
                    srcBuf.get(row, 0, planeW)
                    dstBuf.position(dstRowStart)
                    dstBuf.put(row, 0, planeW)
                } else {
                    for (x in 0 until planeW) {
                        dstBuf.put(dstRowStart + x * dp.pixelStride, srcBuf.get(srcRowStart + x * sp.pixelStride))
                    }
                }
            }
        }
    }

    fun release() {
        synchronized(codecLock) {
            running.set(false)
            freeInputBuffers.clear()
            runCatching { codec.stop() }
            runCatching { codec.release() }
        }
        callbackThread.quitSafely()
    }
}
