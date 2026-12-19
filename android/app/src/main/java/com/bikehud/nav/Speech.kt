package com.bikehud.nav

import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import io.github.jaredmdobson.concentus.OpusApplication
import io.github.jaredmdobson.concentus.OpusEncoder
import io.github.jaredmdobson.concentus.OpusFramesize
import io.github.jaredmdobson.concentus.OpusSignal
import java.io.File
import java.util.Locale
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import kotlin.math.roundToInt

/**
 * 系统语音合成 WAV，压成 24 kHz、60 ms 一包的 Opus，经蓝牙交给码表播。
 * 码表上的解码器和这套参数必须一致。
 */
class Speech(
    private val context: android.content.Context,
    private val ble: BleLink
) {
    @Volatile var busy = false
        private set
    @Volatile var problem: String? = null
        private set

    @Volatile private var pending: String? = null
    @Volatile private var run = true
    private val generation = AtomicInteger(0)
    private var tts: TextToSpeech? = null
    private val ready = CountDownLatch(1)
    private var encoder: OpusEncoder? = null

    private val worker = Thread({
        try {
            loop()
        } catch (_: InterruptedException) {
        }
    }, "speech").apply { isDaemon = true }

    fun start() {
        Handler(Looper.getMainLooper()).post {
            tts = TextToSpeech(context) { status ->
                if (status == TextToSpeech.SUCCESS) {
                    val lang = tts?.setLanguage(Locale.CHINA)
                    if (lang == TextToSpeech.LANG_MISSING_DATA || lang == TextToSpeech.LANG_NOT_SUPPORTED) {
                        tts?.language = Locale.CHINESE
                    }
                } else {
                    problem = "这台手机没有可用的语音引擎"
                }
                ready.countDown()
            }
        }
        worker.start()
    }

    fun stop() {
        run = false
        pending = null
        generation.incrementAndGet()
        worker.interrupt()
        Handler(Looper.getMainLooper()).post {
            tts?.shutdown()
            tts = null
        }
    }

    /** 后来的一句会替换还没开始播的那句。 */
    fun say(text: String) {
        val line = text.trim()
        if (line.isEmpty() || !run) return
        if (pending == line) return
        pending = line
    }

    /** 马上停掉正在播的和排队的。 */
    fun halt() {
        pending = null
        generation.incrementAndGet()
    }

    private fun loop() {
        ready.await(8, TimeUnit.SECONDS)
        val engine = tts
        if (engine == null || problem != null) {
            if (problem == null) problem = "语音引擎没有准备好"
            return
        }
        val enc = OpusEncoder(RATE, 1, OpusApplication.OPUS_APPLICATION_VOIP)
        enc.bitrate = 16000
        enc.complexity = 5
        enc.useVBR = false
        enc.useDTX = false
        enc.signalType = OpusSignal.OPUS_SIGNAL_VOICE
        enc.expertFrameDuration = OpusFramesize.OPUS_FRAMESIZE_60_MS
        encoder = enc
        var last = ""
        var lastAt = 0L
        while (run) {
            val text = pending
            if (text == null) {
                busy = false
                Thread.sleep(40)
                continue
            }
            val now = android.os.SystemClock.elapsedRealtime()
            if (text == last && now - lastAt < 5000) {
                if (pending == text) pending = null
                continue
            }
            pending = null
            val gen = generation.get()
            busy = true
            try {
                val pcm = synthesize(engine, text) ?: continue
                if (!run || gen != generation.get() || pending != null) continue
                if (Prefs.board(context, Board.VOICE) == 0) continue
                enc.resetState()
                val frames = encode(enc, pcm)
                if (frames.isEmpty()) continue
                if (!run || gen != generation.get() || pending != null) continue
                send(gen, frames)
                last = text
                lastAt = android.os.SystemClock.elapsedRealtime()
            } catch (_: InterruptedException) {
                break
            } catch (_: Exception) {
            } finally {
                busy = false
            }
        }
    }

    private fun synthesize(engine: TextToSpeech, text: String): ShortArray? {
        val file = File(context.cacheDir, "nav-speak.wav")
        if (file.exists()) file.delete()
        val done = CountDownLatch(1)
        val ok = booleanArrayOf(false)
        engine.setOnUtteranceProgressListener(object : UtteranceProgressListener() {
            override fun onStart(utteranceId: String?) {}
            override fun onDone(utteranceId: String?) {
                ok[0] = true
                done.countDown()
            }
            @Deprecated("Deprecated in Java")
            override fun onError(utteranceId: String?) {
                done.countDown()
            }
            override fun onError(utteranceId: String?, errorCode: Int) {
                done.countDown()
            }
        })
        val result = engine.synthesizeToFile(text, Bundle(), file, "nav")
        if (result != TextToSpeech.SUCCESS) {
            problem = "语音合成失败"
            return null
        }
        if (!done.await(8, TimeUnit.SECONDS) || !ok[0]) {
            problem = "语音合成超时"
            return null
        }
        var lastLen = -1L
        repeat(8) {
            val len = file.length()
            if (len > 44 && len == lastLen) return@repeat
            lastLen = len
            Thread.sleep(20)
        }
        val pcm = readWav(file) ?: run {
            problem = "读不到合成的语音"
            return null
        }
        problem = null
        return fade(pcm)
    }

    private fun send(gen: Int, frames: List<ByteArray>) {
        if (!ble.ready.get()) return
        val utt = (gen and 0xff).let { if (it == 0) 1 else it }
        // Keep a short lead without flooding BLE or replacing a still-playing sentence.
        val start = android.os.SystemClock.elapsedRealtime()
        for (i in frames.indices) {
            val wait = start + (i - 8) * 60L - android.os.SystemClock.elapsedRealtime()
            if (wait > 0) Thread.sleep(wait)
            if (!run || gen != generation.get() || pending != null || Prefs.board(context, Board.VOICE) == 0) {
                try {
                    ble.write(Proto.speak(utt, Proto.SPEAK_ABORT, 0, ByteArray(0)), false)
                } catch (_: Exception) {
                }
                return
            }
            val packetLimit = ble.mtu - 3
            if (packetLimit < 6 + frames[i].size) {
                problem = "蓝牙包太小，语音发不出去"
                return
            }
            var flags = 0
            if (i == 0) flags = flags or Proto.SPEAK_START
            if (i == frames.lastIndex) flags = flags or Proto.SPEAK_END
            ble.write(Proto.speak(utt, flags, i, frames[i]), false)
        }
        val finish = start + frames.size * 60L
        while (run && gen == generation.get() && pending == null &&
            android.os.SystemClock.elapsedRealtime() < finish) Thread.sleep(20)
    }

    private fun encode(enc: OpusEncoder, pcm: ShortArray): List<ByteArray> {
        val out = ArrayList<ByteArray>()
        val buf = ByteArray(MAX_PACKET)
        var at = 0
        while (at < pcm.size) {
            val n = minOf(FRAME, pcm.size - at)
            val frame = if (n == FRAME) pcm else ShortArray(FRAME).also { pcm.copyInto(it, 0, at, at + n) }
            val src = if (n == FRAME) pcm else frame
            val off = if (n == FRAME) at else 0
            val len = enc.encode(src, off, FRAME, buf, 0, buf.size)
            if (len <= 0 || len > MAX_PACKET) break
            out.add(buf.copyOf(len))
            at += FRAME
        }
        return out
    }

    private fun fade(pcm: ShortArray): ShortArray {
        val n = minOf(pcm.size / 2, RATE / 100)
        for (i in 0 until n) {
            val g = i / n.toFloat()
            pcm[i] = (pcm[i] * g).roundToInt().toShort()
            val j = pcm.lastIndex - i
            pcm[j] = (pcm[j] * g).roundToInt().toShort()
        }
        return pcm
    }

    private fun readWav(file: File): ShortArray? {
        val b = file.readBytes()
        if (b.size < 44 || b[0] != 'R'.code.toByte()) return null
        var rate = 0
        var channels = 1
        var bits = 16
        var dataAt = -1
        var dataLen = 0
        var i = 12
        while (i + 8 <= b.size) {
            val id = String(b, i, 4, Charsets.US_ASCII)
            val size = le32(b, i + 4)
            val start = i + 8
            if (size < 0 || start > b.size) break
            val n = minOf(size, b.size - start)
            if (id == "fmt " && n >= 16) {
                channels = le16(b, start + 2).coerceAtLeast(1)
                rate = le32(b, start + 4)
                bits = le16(b, start + 14)
            } else if (id == "data") {
                dataAt = start
                dataLen = n
            }
            val step = size + (size and 1)
            val next = start + step
            if (next <= i) break
            i = next
        }
        if (dataAt < 0 || rate <= 0 || bits != 16 || channels !in 1..2) return null
        val samples = dataLen / (2 * channels)
        if (samples < RATE / 20) return null
        val mono = ShortArray(samples)
        var p = dataAt
        for (s in 0 until samples) {
            if (p + 1 >= b.size) break
            mono[s] = le16(b, p).toShort()
            p += 2 * channels
        }
        return resample(mono, rate, RATE)
    }

    private fun resample(src: ShortArray, srcRate: Int, dstRate: Int): ShortArray {
        if (srcRate == dstRate) return src
        val n = (src.size.toLong() * dstRate / srcRate).toInt().coerceAtLeast(1)
        val out = ShortArray(n)
        val scale = srcRate.toDouble() / dstRate
        for (i in 0 until n) {
            val x = i * scale
            val j = x.toInt().coerceIn(0, src.lastIndex)
            val f = (x - j).coerceIn(0.0, 1.0)
            val a = src[j].toInt()
            val c = src[(j + 1).coerceAtMost(src.lastIndex)].toInt()
            out[i] = (a + (c - a) * f).roundToInt().coerceIn(-32768, 32767).toShort()
        }
        return out
    }

    private fun le16(b: ByteArray, at: Int): Int {
        return (b[at].toInt() and 0xff) or ((b[at + 1].toInt() and 0xff) shl 8)
    }

    private fun le32(b: ByteArray, at: Int): Int {
        return le16(b, at) or (le16(b, at + 2) shl 16)
    }

    companion object {
        const val RATE = 24000
        const val FRAME = RATE * 60 / 1000
        const val MAX_PACKET = 200
    }
}
