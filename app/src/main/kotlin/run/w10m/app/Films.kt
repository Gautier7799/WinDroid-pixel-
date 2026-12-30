package run.w10m.app

import android.graphics.ImageFormat
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Handler
import android.os.HandlerThread
import android.os.ParcelFileDescriptor
import android.system.Os
import android.util.Log
import java.io.FileDescriptor
import java.io.IOException
import java.nio.ByteBuffer
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

private const val TAG = "W10M.films"

/**
 * The memory with the films (kernel/driver/common/video.hpp, crates/w10m-camera/src/films.rs). `memory` is what open() gave;
 * after close() it is worthless, and nobody checks that.
 */
internal object Reel {
    init {
        System.loadLibrary("w10mcamera")
    }

    const val SEATS = 8
    /** For turn, sleep and wake: not one seat, but that a film has got one. */
    const val ALL = -1
    const val HEAD = 0
    const val DATA = 1
    const val END = 2
    const val DAMAGED = -2

    /** Takes the descriptor over, also when it gives 0: the memory is not the one it should be. */
    @JvmStatic external fun open(fd: Int): Long
    @JvmStatic external fun close(memory: Long)

    /** Another number whenever there is something to do. sleep() ends as soon as it is not `seen` any more. */
    @JvmStatic external fun turn(memory: Long, seat: Int): Int
    @JvmStatic external fun sleep(memory: Long, seat: Int, seen: Int, ms: Int)
    @JvmStatic external fun wake(memory: Long, seat: Int)

    /** Width and height of a film that nobody serves yet: from now on the caller does. 0: there is none. */
    @JvmStatic external fun serve(memory: Long, seat: Int): Long
    @JvmStatic external fun isBegun(memory: Long, seat: Int): Boolean
    @JvmStatic external fun film(memory: Long, seat: Int): Int
    @JvmStatic external fun state(memory: Long, seat: Int, runs: Boolean)
    @JvmStatic external fun leave(memory: Long, seat: Int)

    /** Windows begins a new one when it jumps in the film. What is of another one is not wanted. */
    @JvmStatic external fun epoch(memory: Long, seat: Int): Int

    /** The kind of the next piece, -1 for none. */
    @JvmStatic external fun piece(memory: Long, seat: Int): Int
    @JvmStatic external fun pieceEpoch(memory: Long, seat: Int): Int
    @JvmStatic external fun pieceTime(memory: Long, seat: Int): Long
    /** How many bytes it has, and it is taken out; -1: more than there is room for. */
    @JvmStatic external fun read(memory: Long, seat: Int, to: ByteBuffer): Int
    @JvmStatic external fun skip(memory: Long, seat: Int)

    /** Whether there is a place for a picture, or for the end. */
    @JvmStatic external fun hasRoom(memory: Long, seat: Int): Boolean
    @JvmStatic external fun finish(memory: Long, seat: Int, epoch: Int)
    @JvmStatic external fun put(
        memory: Long, seat: Int, epoch: Int, us: Long, left: Int, top: Int, width: Int, height: Int, y: ByteBuffer, u: ByteBuffer, v: ByteBuffer,
        yRow: Int, uvRow: Int, uvStep: Int,
    ): Boolean
}

/**
 * Decodes for Windows: H.264, with the decoders of the phone. Each film has a thread and a decoder of its own, for as long as a
 * program in Windows has it.
 */
class Films {
    private var hall: Hall? = null

    /** "F 1", with the memory: a program wants to see a film for the first time. On a thread of the link, as gone(). */
    fun take(descriptor: FileDescriptor?) {
        val fd = descriptor?.let { d -> ParcelFileDescriptor.dup(d).detachFd().also { Os.close(d) } } ?: return
        gone()
        val memory = Reel.open(fd)
        if (memory != 0L) hall = Hall(memory) else Log.w(TAG, "not the memory it should be")
    }

    /** The connection to Windows has ended. */
    fun gone() {
        hall?.close()
        hall = null
    }
}

private class Hall(private val memory: Long) {
    @Volatile private var closes = false
    /** For the end: the memory goes when close() does not use it any more. */
    private val lock = Any()

    init {
        thread(name = "films") {
            val films = Executors.newCachedThreadPool { Thread(it, "film") }
            while (!closes) {
                val turn = Reel.turn(memory, Reel.ALL)
                for (seat in 0 until Reel.SEATS) {
                    val size = Reel.serve(memory, seat)
                    if (size != 0L) films.execute { Show(memory, seat, (size shr 32).toInt(), size.toInt(), ::closes).run() }
                }
                Reel.sleep(memory, Reel.ALL, turn, 600_000)
            }
            films.shutdown()
            while (!films.awaitTermination(1, TimeUnit.MINUTES)) Log.w(TAG, "a decoder does not end")
            synchronized(lock) { Reel.close(memory) }
        }
    }

    /** Does not wait: the thread gives the memory back when the last film has ended. */
    fun close() = synchronized(lock) {
        closes = true
        for (seat in Reel.ALL until Reel.SEATS) Reel.wake(memory, seat)
    }
}

/** One film. Everything but the decoder's own calls happens in run(). */
private class Show(private val memory: Long, private val seat: Int, private val width: Int, private val height: Int, private val closes: () -> Boolean) {
    private class Output(val index: Int, val time: Long, val bytes: Int, val last: Boolean)

    private val lock = Any()
    private val inputs = ArrayDeque<Int>()
    private val outputs = ArrayDeque<Output>()
    private var broken: Exception? = null

    private val film = Reel.film(memory, seat)
    private val calls = HandlerThread("film calls").apply { start() }
    private val handler = Handler(calls.looper)
    /** Pieces that the decoder has had since it began anew. */
    private var inside = 0
    private var epoch = 0
    /** For the log: how many pictures Windows has got, and how long it took to copy them. */
    private var pictures = 0
    private var copying = 0L

    private fun isWanted() = !closes() && Reel.film(memory, seat) == film

    fun run() {
        var codec: MediaCodec? = null
        try {
            if (Reel.isBegun(memory, seat)) throw IOException("it was begun by an app that is gone")
            codec = open()
            Reel.state(memory, seat, true)
            decode(codec)
        } catch (e: Exception) { // CodecException, IllegalStateException, and what is not as it should be
            Log.w(TAG, "film $film, $width x $height", e)
            Reel.state(memory, seat, false)
            while (isWanted()) Reel.sleep(memory, seat, Reel.turn(memory, seat), 1000)
        } finally {
            runCatching { codec?.release() }
            calls.quit()
            calls.join()
            if (pictures > 0) Log.i(TAG, "film $film ends: $pictures pictures, ${copying / pictures / 1000} us for each to copy")
            Reel.leave(memory, seat)
        }
    }

    private fun decode(codec: MediaCodec) {
        epoch = Reel.epoch(memory, seat)
        var ends = false // the last output was there, and Windows does not know yet
        while (isWanted()) {
            val turn = Reel.turn(memory, seat)
            val now = Reel.epoch(memory, seat)
            if (now != epoch) {
                epoch = now
                ends = false
                restart(codec)
            }
            synchronized(lock) { broken }?.let { throw it }
            var worked = false
            if (Reel.hasRoom(memory, seat)) {
                if (ends) {
                    Reel.finish(memory, seat, epoch)
                    ends = false
                    restart(codec) // after its end a decoder takes nothing more
                    continue
                }
                synchronized(lock) { outputs.removeFirstOrNull() }?.let {
                    give(codec, it)
                    ends = it.last
                    worked = true
                }
            }
            if (feed(codec)) worked = true
            if (!worked) Reel.sleep(memory, seat, turn, 1000)
        }
    }

    /** The next piece to the decoder. false: there is none, or nowhere to put it. */
    private fun feed(codec: MediaCodec): Boolean {
        val kind = Reel.piece(memory, seat)
        if (kind == Reel.DAMAGED) throw IOException("a damaged piece")
        if (kind < 0) return false
        val of = Reel.pieceEpoch(memory, seat)
        if (of != epoch) {
            // Either from before the jump, or Windows has just jumped again.
            if (of != Reel.epoch(memory, seat)) Reel.skip(memory, seat)
            return true
        }
        if (kind == Reel.END && inside == 0) {
            if (!Reel.hasRoom(memory, seat)) return false
            Reel.finish(memory, seat, epoch)
            Reel.skip(memory, seat)
            return true
        }
        val index = synchronized(lock) { inputs.removeFirstOrNull() } ?: return false
        if (kind == Reel.END) {
            codec.queueInputBuffer(index, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
            Reel.skip(memory, seat)
            return true
        }
        val time = Reel.pieceTime(memory, seat)
        val buffer = codec.getInputBuffer(index) ?: throw IOException("no buffer")
        val bytes = Reel.read(memory, seat, buffer)
        if (bytes < 0) throw IOException("a piece that is larger than ${buffer.capacity()} bytes")
        codec.queueInputBuffer(index, 0, bytes, time, if (kind == Reel.HEAD) MediaCodec.BUFFER_FLAG_CODEC_CONFIG else 0)
        if (kind == Reel.DATA) ++inside
        return true
    }

    private fun give(codec: MediaCodec, o: Output) {
        if (o.bytes > 0) {
            val begun = System.nanoTime()
            val image = codec.getOutputImage(o.index) ?: throw IOException("the decoder does not show its pictures")
            image.use {
                if (it.format != ImageFormat.YUV_420_888) throw IOException("pictures of the format ${it.format}")
                val (y, u, v) = it.planes
                val seen = it.cropRect
                val done = Reel.put(
                    memory, seat, epoch, o.time, seen.left, seen.top, seen.width(), seen.height(), y.buffer, u.buffer, v.buffer, y.rowStride, u.rowStride, u.pixelStride,
                )
                if (!done) throw IOException("a picture of ${it.width} x ${it.height}, to be seen $seen")
            }
            ++pictures
            copying += System.nanoTime() - begun
        }
        codec.releaseOutputBuffer(o.index, false)
    }

    /** Forgets everything that it has had. */
    private fun restart(codec: MediaCodec) {
        codec.flush()
        // Calls from before are still on their way, for buffers that are not ours any more.
        val done = CountDownLatch(1)
        handler.post(done::countDown)
        done.await()
        synchronized(lock) {
            inputs.clear()
            outputs.clear()
        }
        inside = 0
        codec.start()
    }

    /** The phone's first choice for this size, or the next one that takes it. */
    private fun open(): MediaCodec {
        val format = MediaFormat.createVideoFormat(MIME, width, height)
        format.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Flexible)
        format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, (width * height * 3 / 4).coerceIn(1 shl 19, 4 shl 20))
        val all = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
            .filter { c -> !c.isEncoder && c.supportedTypes.any { it.equals(MIME, true) } }
            .sortedBy { if (it.getCapabilitiesForType(MIME).videoCapabilities?.isSizeSupported(width, height) == true) 0 else 1 }
        var why: Exception? = null
        for (info in all) {
            val codec = try {
                MediaCodec.createByCodecName(info.name)
            } catch (e: Exception) {
                why = e
                continue
            }
            try {
                codec.setCallback(Calls(), handler)
                codec.configure(format, null, null, 0)
                codec.start()
                Log.i(TAG, "film $film, $width x $height: ${info.name}")
                return codec
            } catch (e: Exception) {
                Log.w(TAG, "film $film: not with ${info.name}: $e")
                why = e
                codec.release()
            }
        }
        throw IOException("no decoder", why)
    }

    private inner class Calls : MediaCodec.Callback() {
        override fun onInputBufferAvailable(codec: MediaCodec, index: Int) = add { inputs.add(index) }
        override fun onOutputBufferAvailable(codec: MediaCodec, index: Int, info: MediaCodec.BufferInfo) =
            add { outputs.add(Output(index, info.presentationTimeUs, info.size, info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0)) }
        override fun onError(codec: MediaCodec, e: MediaCodec.CodecException) = add { broken = e }
        override fun onOutputFormatChanged(codec: MediaCodec, format: MediaFormat) = Unit // each picture says itself how it is

        private fun add(what: () -> Unit) {
            synchronized(lock, what)
            Reel.wake(memory, seat)
        }
    }

    private companion object {
        const val MIME = MediaFormat.MIMETYPE_VIDEO_AVC
    }
}
