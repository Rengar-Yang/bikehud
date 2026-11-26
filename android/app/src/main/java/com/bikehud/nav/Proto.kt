package com.bikehud.nav

import java.util.zip.CRC32
import java.util.zip.Deflater

/** 和固件 nav_model.cc 同一套小端协议。 */
object Proto {
    const val NAV_LEN = 72
    const val FLAG_NIGHT = 0x01
    const val FLAG_OFFROUTE = 0x02
    const val FLAG_SIM = 0x04
    const val FLAG_ROUTE = 0x08
    const val FLAG_REROUTE = 0x10
    const val NONE16 = 0xFFFF

    fun utf8Fit(raw: ByteArray, limit: Int): Int {
        var end = minOf(raw.size, limit)
        if (end == raw.size || end == 0) return end
        while (end > 0 && (raw[end - 1].toInt() and 0xC0) == 0x80) end--
        if (end == 0) return 0
        val lead = raw[end - 1].toInt() and 0xFF
        val seq = when {
            lead and 0x80 == 0 -> 1
            lead and 0xE0 == 0xC0 -> 2
            lead and 0xF0 == 0xE0 -> 3
            lead and 0xF8 == 0xF0 -> 4
            else -> 1
        }
        return if (end - 1 + seq > limit) end - 1 else end
    }

    private fun put16(out: ByteArray, at: Int, v: Int) {
        out[at] = (v and 0xff).toByte()
        out[at + 1] = (v ushr 8 and 0xff).toByte()
    }

    private fun put24(out: ByteArray, at: Int, v: Int) {
        out[at] = (v and 0xff).toByte()
        out[at + 1] = (v ushr 8 and 0xff).toByte()
        out[at + 2] = (v ushr 16 and 0xff).toByte()
    }

    private fun put32(out: ByteArray, at: Int, v: Int) {
        out[at] = (v and 0xff).toByte()
        out[at + 1] = (v ushr 8 and 0xff).toByte()
        out[at + 2] = (v ushr 16 and 0xff).toByte()
        out[at + 3] = (v ushr 24 and 0xff).toByte()
    }

    class Nav(
        val speedX10: Int,
        val bearingX10: Int,
        val distTurnM: Int,
        val remainM: Int,
        val etaMin: Int,
        val maneuver: Int,
        val latE7: Int,
        val lngE7: Int,
        val name: String,
        val speedLimit: Int = 0,
        val flags: Int = 0,
        val lightDist: Int = NONE16,
        val lightsLeft: Int = 0,
        val camDist: Int = NONE16,
        val progressPm: Int = NONE16,
        val clockMin: Int = NONE16,
        val nextManeuver: Int = 0,
        val dlPct: Int = 0xFF,
        val signManeuver: Int = 0,
        val signDist: Int = NONE16
    )

    fun nav(n: Nav): ByteArray {
        val raw = n.name.toByteArray(Charsets.UTF_8)
        val len = utf8Fit(raw, 31)
        val out = ByteArray(NAV_LEN)
        out[0] = 0x01
        put16(out, 1, n.speedX10)
        put16(out, 3, n.bearingX10)
        put32(out, 5, n.distTurnM)
        put32(out, 9, n.remainM)
        put16(out, 13, n.etaMin)
        out[15] = n.maneuver.toByte()
        put32(out, 16, n.latE7)
        put32(out, 20, n.lngE7)
        out[24] = n.speedLimit.coerceIn(0, 255).toByte()
        if (len > 0) raw.copyInto(out, 25, 0, len)
        out[57] = n.flags.toByte()
        put16(out, 58, n.lightDist.coerceIn(0, NONE16))
        out[60] = n.lightsLeft.coerceIn(0, 255).toByte()
        put16(out, 61, n.camDist.coerceIn(0, NONE16))
        put16(out, 63, n.progressPm.coerceIn(0, NONE16))
        put16(out, 65, n.clockMin.coerceIn(0, NONE16))
        out[67] = n.nextManeuver.toByte()
        out[68] = n.dlPct.coerceIn(0, 255).toByte()
        out[69] = n.signManeuver.coerceIn(0, 255).toByte()
        put16(out, 70, n.signDist.coerceIn(0, NONE16))
        return out
    }

    class Frame(val header: ByteArray, val z: ByteArray, val id: Int, val rawSize: Int)

    fun frame(id: Int, latE7: Int, lngE7: Int, raw: ByteArray): Frame {
        val deflater = Deflater(Deflater.BEST_COMPRESSION)
        deflater.setInput(raw)
        deflater.finish()
        val bos = java.io.ByteArrayOutputStream(raw.size / 2 + 64)
        val buf = ByteArray(16384)
        while (!deflater.finished()) {
            val n = deflater.deflate(buf)
            bos.write(buf, 0, n)
        }
        deflater.end()
        val z = bos.toByteArray()
        val crc = CRC32().apply { update(z) }.value.toInt()
        val head = ByteArray(24)
        head[0] = 0x05
        head[1] = 3
        put32(head, 2, latE7)
        put32(head, 6, lngE7)
        put32(head, 10, raw.size)
        put32(head, 14, z.size)
        put32(head, 18, crc)
        put16(head, 22, id)
        return Frame(head, z, id, raw.size)
    }

    fun chunk(offset: Int, z: ByteArray, len: Int): ByteArray {
        val out = ByteArray(4 + len)
        out[0] = 0x02
        put24(out, 1, offset)
        z.copyInto(out, 4, offset, offset + len)
        return out
    }

    fun commit(id: Int): ByteArray {
        val out = ByteArray(3)
        out[0] = 0x06
        put16(out, 1, id)
        return out
    }

    fun settings(values: Map<Int, Int>): ByteArray {
        val out = ByteArray(1 + values.size * 2)
        out[0] = 0x07
        var i = 1
        for ((k, v) in values) {
            out[i++] = k.toByte()
            out[i++] = v.coerceIn(0, 255).toByte()
        }
        return out
    }

    fun askSettings(): ByteArray = byteArrayOf(0x08)

    /** 天气：当前气温、天气、几小时后下雨（0 正在下，0xFE 今天有雨但不知几点，0xFF 不下）、之后 6 小时。 */
    fun weather(f: Forecast): ByteArray {
        val out = ByteArray(20)
        out[0] = 0x09
        out[1] = f.temp.coerceIn(-60, 60).toByte()
        out[2] = f.kind.toByte()
        val r = f.rainIn()
        out[3] = when {
            r >= 0 -> r.coerceAtMost(12)
            f.rainToday() -> 0xFE
            else -> 0xFF
        }.toByte()
        out[4] = f.pop3().coerceIn(0, 100).toByte()
        val (lo, hi) = f.range12()
        out[5] = lo.coerceIn(-60, 60).toByte()
        out[6] = hi.coerceIn(-60, 60).toByte()
        out[7] = f.windLevel.coerceIn(0, 12).toByte()
        for (i in 0 until 6) {
            val h = f.hours.getOrNull(i) ?: break
            out[8 + i * 2] = h.kind.toByte()
            out[9 + i * 2] = (h.temp.coerceIn(-60, 60) + 128).toByte()
        }
        return out
    }
}
