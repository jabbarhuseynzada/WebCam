package com.phonecam.app.stream

import android.annotation.SuppressLint
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaRecorder
import android.util.Log
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Microphone capture: 48 kHz mono S16LE, delivered in 20 ms chunks (1920 bytes).
 * Caller must hold RECORD_AUDIO permission before constructing.
 */
class AudioCapture(private val listener: Listener) {
    interface Listener {
        fun onAudioChunk(pcm: ByteArray, ptsMicros: Long)
    }

    companion object {
        const val SAMPLE_RATE = 48000
        const val CHANNELS = 1
        private const val CHUNK_SAMPLES = SAMPLE_RATE / 50 // 20 ms
        private const val CHUNK_BYTES = CHUNK_SAMPLES * 2
        private const val TAG = "AudioCapture"
    }

    private val running = AtomicBoolean(false)
    private var thread: Thread? = null
    private var record: AudioRecord? = null

    @SuppressLint("MissingPermission")
    fun start() {
        if (!running.compareAndSet(false, true)) return
        val minBuf = AudioRecord.getMinBufferSize(
            SAMPLE_RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT
        )
        val rec = AudioRecord(
            MediaRecorder.AudioSource.CAMCORDER,
            SAMPLE_RATE,
            AudioFormat.CHANNEL_IN_MONO,
            AudioFormat.ENCODING_PCM_16BIT,
            maxOf(minBuf, CHUNK_BYTES * 4)
        )
        if (rec.state != AudioRecord.STATE_INITIALIZED) {
            Log.e(TAG, "AudioRecord init failed")
            running.set(false)
            rec.release()
            return
        }
        record = rec
        rec.startRecording()
        thread = Thread({
            val buf = ByteArray(CHUNK_BYTES)
            while (running.get()) {
                var off = 0
                while (off < CHUNK_BYTES && running.get()) {
                    val n = rec.read(buf, off, CHUNK_BYTES - off)
                    if (n <= 0) break
                    off += n
                }
                if (off == CHUNK_BYTES) {
                    listener.onAudioChunk(buf.copyOf(), System.nanoTime() / 1000)
                }
            }
        }, "pc-audio").apply { start() }
    }

    fun stop() {
        if (!running.compareAndSet(true, false)) return
        thread?.join(500)
        record?.let {
            runCatching { it.stop() }
            it.release()
        }
        record = null
    }
}
