package com.phonecam.app.stream

import android.util.Log
import org.json.JSONObject
import java.io.IOException
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Single-client TCP server. Owns the accept loop, per-client writer/reader threads,
 * and the bounded send queue with the video drop policy from docs/PROTOCOL.md.
 */
class StreamServer(
    private val port: Int = Protocol.PORT,
    private val listener: Listener,
) {
    interface Listener {
        /** Called on a fresh, validated connection. Send config + CSD, then force a keyframe. */
        fun onClientConnected()
        fun onClientDisconnected()
        fun onNeedKeyframe()
        fun onControl(command: JSONObject)
    }

    private companion object {
        const val TAG = "StreamServer"
        const val QUEUE_CAPACITY = 120 // ~4s of video at 30fps; audio packets are tiny
        const val KEEPALIVE_INTERVAL_MS = 2000L
    }

    private val running = AtomicBoolean(false)
    private var serverSocket: ServerSocket? = null
    private var acceptThread: Thread? = null

    @Volatile private var client: ClientConnection? = null

    val hasClient: Boolean get() = client != null

    fun start() {
        if (!running.compareAndSet(false, true)) return
        acceptThread = Thread({
            try {
                val server = ServerSocket(port)
                serverSocket = server
                while (running.get()) {
                    val socket = server.accept()
                    handleNewClient(socket)
                }
            } catch (e: IOException) {
                if (running.get()) Log.e(TAG, "accept loop failed", e)
            }
        }, "pc-accept").apply { start() }
    }

    fun stop() {
        if (!running.compareAndSet(true, false)) return
        runCatching { serverSocket?.close() }
        client?.close()
        client = null
        acceptThread?.join(1000)
    }

    /**
     * Queues a packet for the connected client, if any. Video frames are dropped when the
     * queue is full (then a keyframe is requested); other types block briefly.
     */
    fun send(packet: Packet) {
        val c = client ?: return
        if (!c.enqueue(packet)) listener.onNeedKeyframe()
    }

    private fun handleNewClient(socket: Socket) {
        socket.tcpNoDelay = true
        val conn = try {
            ClientConnection(socket)
        } catch (e: IOException) {
            Log.w(TAG, "handshake failed: ${e.message}")
            runCatching { socket.close() }
            return
        }
        client?.close() // new connection replaces the old one
        client = conn
        conn.startThreads()
        listener.onClientConnected()
    }

    private inner class ClientConnection(private val socket: Socket) {
        private val queue = LinkedBlockingQueue<Packet>(QUEUE_CAPACITY)
        private val open = AtomicBoolean(true)

        init {
            // Handshake: 4-byte magic + u16 version + u16 reserved
            socket.soTimeout = 5000
            val hs = ByteArray(8)
            java.io.DataInputStream(socket.getInputStream()).readFully(hs)
            if (!hs.copyOfRange(0, 4).contentEquals(Protocol.MAGIC)) throw IOException("bad magic")
            val version = (hs[4].toInt() and 0xFF) or ((hs[5].toInt() and 0xFF) shl 8)
            if (version != Protocol.VERSION) throw IOException("unsupported version $version")
            socket.soTimeout = 0
        }

        fun enqueue(packet: Packet): Boolean {
            if (!open.get()) return true
            if (packet.type == Protocol.TYPE_VIDEO_FRAME) {
                if (!queue.offer(packet)) return false // dropped — caller re-requests keyframe
                return true
            }
            return try {
                queue.offer(packet, 200, TimeUnit.MILLISECONDS)
                true
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
                true
            }
        }

        fun startThreads() {
            Thread({ writeLoop() }, "pc-writer").start()
            Thread({ readLoop() }, "pc-reader").start()
        }

        private fun writeLoop() {
            try {
                val out = socket.getOutputStream()
                while (open.get()) {
                    val packet = queue.poll(KEEPALIVE_INTERVAL_MS, TimeUnit.MILLISECONDS)
                        ?: Packet(Protocol.TYPE_KEEPALIVE, 0, 0, ByteArray(0))
                    out.write(packet.toBytes())
                }
            } catch (e: Exception) {
                if (open.get()) Log.i(TAG, "writer ended: ${e.message}")
            } finally {
                close()
            }
        }

        private fun readLoop() {
            try {
                val input = socket.getInputStream()
                while (open.get()) {
                    val packet = Packet.readFrom(input)
                    when (packet.type) {
                        Protocol.TYPE_CONTROL -> runCatching {
                            listener.onControl(JSONObject(String(packet.payload, Charsets.UTF_8)))
                        }
                        Protocol.TYPE_KEEPALIVE -> {}
                        else -> Log.w(TAG, "unexpected packet type ${packet.type} from client")
                    }
                }
            } catch (e: Exception) {
                if (open.get()) Log.i(TAG, "reader ended: ${e.message}")
            } finally {
                close()
            }
        }

        fun close() {
            if (!open.compareAndSet(true, false)) return
            runCatching { socket.close() }
            if (client === this) {
                client = null
                listener.onClientDisconnected()
            }
        }
    }
}
