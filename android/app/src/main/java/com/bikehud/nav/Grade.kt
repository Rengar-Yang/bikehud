package com.bikehud.nav

import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.util.Locale
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * 沿骑行路线取样高程（Open-Meteo / Copernicus，坐标先转回 WGS84）。
 * 坡度按相邻样点的升高除以路程，短刺滤掉。取不到高程时返回 null，导航照常走。
 */
class GradeProfile(val segments: List<Seg>, val ascentM: Int, val descentM: Int) {
    class Seg(val start: Double, val end: Double, val grade: Double, val rise: Double) {
        val kind = when {
            grade >= CLIMB -> Grade.UP
            grade <= -CLIMB -> Grade.DOWN
            else -> Grade.FLAT
        }
        val worth = abs(grade) >= 0.035 && (abs(rise) >= 8.0 || end - start >= 150.0)
    }

    fun segmentAt(along: Double): Seg? {
        var lo = 0
        var hi = segments.size - 1
        while (lo <= hi) {
            val mid = (lo + hi) ushr 1
            val seg = segments[mid]
            when {
                along < seg.start -> hi = mid - 1
                along > seg.end -> lo = mid + 1
                else -> return seg
            }
        }
        return null
    }

    fun kindAt(along: Double) = segmentAt(along)?.kind ?: Grade.FLAT

    /** 当前坡度，单位百分点。没有落在任何段上时当作平路。 */
    fun pctAt(along: Double): Int {
        val seg = segmentAt(along) ?: return 0
        return (seg.grade * 100).roundToInt().coerceIn(-40, 40)
    }

    /** 前方 30 到 560 米内、值得说一声的上坡或下坡。 */
    fun ahead(along: Double): Seg? {
        return segments.firstOrNull { it.worth && it.start > along + 30.0 && it.start - along <= 560.0 }
    }

    companion object {
        private const val CLIMB = 0.025
    }
}

object Grade {
    const val FLAT = 0
    const val UP = 1
    const val DOWN = 2

    fun load(route: RideRoute): GradeProfile? {
        if (route.distanceM < 160 || route.points.size < 2) return null
        val spacing = (route.distanceM / 220.0).coerceAtLeast(100.0)
        val along = ArrayList<Double>()
        val lats = ArrayList<Double>()
        val lngs = ArrayList<Double>()
        var d = 0.0
        while (d < route.distanceM) {
            val wgs = Geo.gcjToWgs(route.pose(d).first.lng, route.pose(d).first.lat)
            along.add(d)
            lats.add(wgs.lat)
            lngs.add(wgs.lng)
            d += spacing
        }
        val end = route.points.last()
        val wgsEnd = Geo.gcjToWgs(end.lng, end.lat)
        if (along.last() < route.distanceM - 1) {
            along.add(route.distanceM)
            lats.add(wgsEnd.lat)
            lngs.add(wgsEnd.lng)
        }
        val elev = fetch(lats, lngs) ?: return null
        smooth(elev)
        val micro = ArrayList<GradeProfile.Seg>()
        for (i in 0 until along.size - 1) {
            val len = along[i + 1] - along[i]
            if (len < 1) continue
            var rise = elev[i + 1] - elev[i]
            if (abs(rise) > len * 0.22) rise = 0.0
            micro.add(GradeProfile.Seg(along[i], along[i + 1], rise / len, rise))
        }
        if (micro.isEmpty()) return null
        val merged = ArrayList<GradeProfile.Seg>()
        var s = micro[0].start
        var e = micro[0].end
        var rise = micro[0].rise
        var kind = micro[0].kind
        fun flush() {
            val len = (e - s).coerceAtLeast(1.0)
            merged.add(GradeProfile.Seg(s, e, rise / len, rise))
        }
        for (i in 1 until micro.size) {
            val m = micro[i]
            if (m.kind == kind) {
                e = m.end
                rise += m.rise
            } else {
                flush()
                s = m.start
                e = m.end
                rise = m.rise
                kind = m.kind
            }
        }
        flush()
        var up = 0.0
        var down = 0.0
        for (seg in merged) {
            if (seg.rise >= 2) up += seg.rise
            if (seg.rise <= -2) down -= seg.rise
        }
        return GradeProfile(merged, up.roundToInt(), down.roundToInt())
    }

    private fun smooth(elev: DoubleArray) {
        val raw = elev.copyOf()
        for (i in elev.indices) {
            var sum = 0.0
            var n = 0
            for (k in i - 1..i + 1) {
                if (k in raw.indices) {
                    sum += raw[k]
                    n++
                }
            }
            if (n > 0) elev[i] = sum / n
        }
    }

    private fun fetch(lats: List<Double>, lngs: List<Double>): DoubleArray? {
        val elev = DoubleArray(lats.size) { Double.NaN }
        var i = 0
        while (i < lats.size) {
            val n = minOf(90, lats.size - i)
            val lat = (i until i + n).joinToString(",") { "%.5f".format(Locale.US, lats[it]) }
            val lng = (i until i + n).joinToString(",") { "%.5f".format(Locale.US, lngs[it]) }
            val url = "https://api.open-meteo.com/v1/elevation?latitude=$lat&longitude=$lng"
            val arr = try {
                val body = http(url)
                JSONObject(body).optJSONArray("elevation")
            } catch (_: Exception) {
                return null
            } ?: return null
            if (arr.length() < n) return null
            for (k in 0 until n) {
                if (!arr.isNull(k)) elev[i + k] = arr.optDouble(k, Double.NaN)
            }
            i += n
        }
        var last = Double.NaN
        for (k in elev.indices) {
            if (elev[k].isNaN()) elev[k] = last else last = elev[k]
        }
        last = Double.NaN
        for (k in elev.indices.reversed()) {
            if (elev[k].isNaN()) elev[k] = last else last = elev[k]
        }
        if (elev.any { it.isNaN() }) return null
        return elev
    }

    private fun http(url: String): String {
        val conn = (URL(url).openConnection() as HttpURLConnection).apply {
            connectTimeout = 8000
            readTimeout = 12000
            setRequestProperty("User-Agent", "BikeHud/1.0")
        }
        try {
            val code = conn.responseCode
            val stream = if (code in 200..299) conn.inputStream else conn.errorStream
            val body = stream?.readBytes() ?: ByteArray(0)
            if (code !in 200..299) throw IllegalStateException("HTTP $code")
            return body.toString(Charsets.UTF_8)
        } finally {
            conn.disconnect()
        }
    }
}
