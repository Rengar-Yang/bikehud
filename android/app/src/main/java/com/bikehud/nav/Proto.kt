package com.bikehud.nav

/** 和固件 nav_model.cc 同一套小端协议。 */
object Proto {
    private fun utf8Fit(raw: ByteArray, limit: Int): Int {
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

    private fun u16(v: Int): ByteArray = byteArrayOf(
        (v and 0xff).toByte(),
        (v ushr 8 and 0xff).toByte()
    )

    private fun u32(v: Int): ByteArray = byteArrayOf(
        (v and 0xff).toByte(),
        (v ushr 8 and 0xff).toByte(),
        (v ushr 16 and 0xff).toByte(),
        (v ushr 24 and 0xff).toByte()
    )

    fun nav(
        speedX10: Int,
        bearingX10: Int,
        distTurnM: Int,
        remainM: Int,
        etaMin: Int,
        maneuver: Int,
        latE7: Int,
        lngE7: Int,
        localHour: Int,
        name: String
    ): ByteArray {
        val raw = name.toByteArray(Charsets.UTF_8)
        val n = utf8Fit(raw, 31)
        val out = ByteArray(57)
        out[0] = 0x01
        u16(speedX10).copyInto(out, 1)
        u16(bearingX10).copyInto(out, 3)
        u32(distTurnM).copyInto(out, 5)
        u32(remainM).copyInto(out, 9)
        u16(etaMin).copyInto(out, 13)
        out[15] = maneuver.toByte()
        u32(latE7).copyInto(out, 16)
        u32(lngE7).copyInto(out, 20)
        // 原先 zoom 位改发本地小时 0..23，供码表昼夜主题
        out[24] = localHour.coerceIn(0, 23).toByte()
        if (n > 0) raw.copyInto(out, 25, 0, n)
        return out
    }

    fun roads(latE7: Int, lngE7: Int, nbytes: Int, nroads: Int, npoints: Int): ByteArray {
        val out = ByteArray(16)
        out[0] = 0x05
        out[1] = 2
        u32(latE7).copyInto(out, 2)
        u32(lngE7).copyInto(out, 6)
        u16(nbytes).copyInto(out, 10)
        u16(nroads).copyInto(out, 12)
        u16(npoints).copyInto(out, 14)
        return out
    }

    fun meta(zoom: Int, latE7: Int, lngE7: Int, w: Int, h: Int, jpegLen: Int): ByteArray {
        val out = ByteArray(18)
        out[0] = 0x03
        out[1] = zoom.toByte()
        u32(latE7).copyInto(out, 2)
        u32(lngE7).copyInto(out, 6)
        u16(w).copyInto(out, 10)
        u16(h).copyInto(out, 12)
        u32(jpegLen).copyInto(out, 14)
        return out
    }

    fun chunk(offset: Int, total: Int, payload: ByteArray): ByteArray {
        val out = ByteArray(5 + payload.size)
        out[0] = 0x02
        u16(offset).copyInto(out, 1)
        u16(total).copyInto(out, 3)
        payload.copyInto(out, 5)
        return out
    }

    /** 打开码表 SoftAP，准备收大地图 */
    fun wifiOn(): ByteArray = byteArrayOf(0x10)

    /** 关闭 SoftAP，把射频还给 BLE */
    fun wifiOff(): ByteArray = byteArrayOf(0x11)
}
