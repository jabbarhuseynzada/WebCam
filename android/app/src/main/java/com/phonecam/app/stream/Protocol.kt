package com.phonecam.app.stream

import java.io.DataInputStream
import java.io.IOException
import java.io.InputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Wire protocol v1 — see docs/PROTOCOL.md. All integers little-endian.
 * Phone listens; desktop connects and sends an 8-byte handshake.
 */
object Protocol {
    const val PORT = 5959
    const val VERSION = 1
    val MAGIC = byteArrayOf(0x50, 0x43, 0x41, 0x4D) // "PCAM"
    const val HEADER_SIZE = 16
    const val SERVICE_TYPE = "_phonecam._tcp."

    const val TYPE_STREAM_CONFIG: Byte = 0x01
    const val TYPE_VIDEO_CSD: Byte = 0x02
    const val TYPE_VIDEO_FRAME: Byte = 0x03
    const val TYPE_AUDIO_FRAME: Byte = 0x04
    const val TYPE_KEEPALIVE: Byte = 0x05
    const val TYPE_CONTROL: Byte = 0x06

    const val FLAG_KEYFRAME: Byte = 0x01
    const val FLAG_MIRROR: Byte = 0x02 // VIDEO_FRAME: receiver flips horizontally
}

class Packet(
    val type: Byte,
    val flags: Byte,
    val ptsMicros: Long,
    val payload: ByteArray,
    /** VIDEO_FRAME only: clockwise rotation (0/90/180/270) to display upright. */
    val rotationDegrees: Short = 0,
) {
    val isKeyframe: Boolean get() = flags.toInt() and Protocol.FLAG_KEYFRAME.toInt() != 0

    /** Serializes header + payload into one buffer for a single socket write. */
    fun toBytes(): ByteArray {
        val buf = ByteBuffer.allocate(Protocol.HEADER_SIZE + payload.size).order(ByteOrder.LITTLE_ENDIAN)
        buf.put(type)
        buf.put(flags)
        buf.putShort(rotationDegrees)
        buf.putInt(payload.size)
        buf.putLong(ptsMicros)
        buf.put(payload)
        return buf.array()
    }

    companion object {
        const val MAX_PAYLOAD = 16 * 1024 * 1024

        @Throws(IOException::class)
        fun readFrom(input: InputStream): Packet {
            val din = DataInputStream(input)
            val header = ByteArray(Protocol.HEADER_SIZE)
            din.readFully(header)
            val buf = ByteBuffer.wrap(header).order(ByteOrder.LITTLE_ENDIAN)
            val type = buf.get()
            val flags = buf.get()
            buf.short // reserved
            val size = buf.int
            val pts = buf.long
            if (size < 0 || size > MAX_PAYLOAD) throw IOException("bad payload size $size")
            val payload = ByteArray(size)
            din.readFully(payload)
            return Packet(type, flags, pts, payload)
        }
    }
}
