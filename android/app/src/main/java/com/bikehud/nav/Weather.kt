package com.bikehud.nav

import android.os.SystemClock
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.util.Locale

data class WxHour(val hour: Int, val temp: Int, val kind: Int, val pop: Int)

data class WxDay(val label: String, val kind: Int, val tmin: Int, val tmax: Int, val pop: Int)

data class Forecast(
    val temp: Int,
    val kind: Int,
    val windLevel: Int,
    /** 从下一个整点开始的逐小时预报；高德只有逐日预报，这里为空 */
    val hours: List<WxHour>,
    val days: List<WxDay>,
    val source: String,
    val at: Long = SystemClock.elapsedRealtime()
) {
    /** 0 正在下，n 表示约 n 小时后下，-1 表示 12 小时内不下 */
    fun rainIn(): Int {
        if (Weather.wet(kind)) return 0
        for ((i, h) in hours.take(12).withIndex()) {
            if (Weather.wet(h.kind) || h.pop >= 60) return i + 1
        }
        return -1
    }

    /** 没有逐小时数据时，只能说今天会不会下 */
    fun rainToday(): Boolean = hours.isEmpty() && days.firstOrNull()?.let { Weather.wet(it.kind) || it.pop >= 60 } == true

    fun pop3(): Int = hours.take(3).maxOfOrNull { it.pop } ?: (days.firstOrNull()?.pop ?: 0)

    fun range12(): Pair<Int, Int> {
        val list = hours.take(12).map { it.temp } + temp
        if (hours.isEmpty()) days.firstOrNull()?.let { return it.tmin to it.tmax }
        return list.min() to list.max()
    }

    fun short(): String = "${Weather.icon(kind)} ${Weather.name(kind)} $temp°"

    fun outlook(): String {
        val r = rainIn()
        val (lo, hi) = range12()
        return when {
            r == 0 -> "正在${Weather.name(kind)}，注意路滑"
            r > 0 -> if (r <= 3) "约 $r 小时后有雨（${pop3()}%）" else "约 $r 小时后有雨"
            rainToday() -> "今天有雨，时间不详"
            hours.isEmpty() -> "今天无雨 $lo~$hi°"
            else -> "12 小时内无雨 $lo~$hi°"
        }
    }
}

/** 天气：先用 Open-Meteo（有逐小时降水概率），连不上再用高德（只有逐日）。 */
object Weather {
    const val NONE = 0
    const val SUN = 1
    const val CLOUD = 2
    const val OVERCAST = 3
    const val FOG = 4
    const val RAIN_S = 5
    const val RAIN_M = 6
    const val RAIN_L = 7
    const val STORM = 8
    const val SNOW = 9

    private const val FRESH_MS = 20 * 60 * 1000L
    private const val RETRY_MS = 90 * 1000L

    @Volatile private var busy = false
    @Volatile private var triedAt = 0L
    @Volatile private var lastErr = ""

    fun wet(kind: Int) = kind >= RAIN_S

    fun name(kind: Int) = when (kind) {
        SUN -> "晴"
        CLOUD -> "多云"
        OVERCAST -> "阴"
        FOG -> "雾"
        RAIN_S -> "小雨"
        RAIN_M -> "中雨"
        RAIN_L -> "大雨"
        STORM -> "雷阵雨"
        SNOW -> "雪"
        else -> "--"
    }

    fun icon(kind: Int) = when (kind) {
        SUN -> "☀"
        CLOUD -> "⛅"
        OVERCAST -> "☁"
        FOG -> "🌫"
        RAIN_S, RAIN_M -> "🌦"
        RAIN_L -> "🌧"
        STORM -> "⛈"
        SNOW -> "❄"
        else -> "·"
    }

    fun error() = lastErr

    /**
     * 过期了就重新拿一次，在后台线程里调用。lat/lng 用高德坐标即可，几百米偏差对天气无所谓。
     * 拿到新数据返回 true。
     */
    fun refresh(lat: Double, lng: Double, amapKey: String, force: Boolean = false): Boolean {
        val now = SystemClock.elapsedRealtime()
        val cur = NavState.weather
        if (busy) return false
        if (!force && cur != null && now - cur.at < FRESH_MS) return false
        if (now - triedAt < RETRY_MS) return false
        busy = true
        triedAt = now
        try {
            val f = try {
                openMeteo(lat, lng)
            } catch (e: Exception) {
                if (amapKey.isBlank()) throw e
                Amap.weather(amapKey, lng, lat)
            }
            NavState.weather = f
            lastErr = ""
            NavState.changed()
            return true
        } catch (e: Exception) {
            lastErr = e.message ?: "天气获取失败"
            return false
        } finally {
            busy = false
        }
    }

    private fun openMeteo(lat: Double, lng: Double): Forecast {
        val url = String.format(
            Locale.US,
            "https://api.open-meteo.com/v1/forecast?latitude=%.3f&longitude=%.3f" +
                "&current=temperature_2m,weather_code,wind_speed_10m" +
                "&hourly=temperature_2m,precipitation_probability,weather_code" +
                "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max" +
                "&timezone=auto&forecast_days=3",
            lat, lng
        )
        val conn = (URL(url).openConnection() as HttpURLConnection).apply {
            connectTimeout = 8000
            readTimeout = 12000
            setRequestProperty("User-Agent", "BikeHud/2.7")
        }
        val root = try {
            if (conn.responseCode !in 200..299) throw IllegalStateException("天气服务 HTTP ${conn.responseCode}")
            JSONObject(conn.inputStream.readBytes().toString(Charsets.UTF_8))
        } finally {
            conn.disconnect()
        }
        val cur = root.getJSONObject("current")
        val curTime = cur.getString("time")
        val hourly = root.getJSONObject("hourly")
        val times = hourly.getJSONArray("time")
        val temps = hourly.getJSONArray("temperature_2m")
        val pops = hourly.getJSONArray("precipitation_probability")
        val codes = hourly.getJSONArray("weather_code")
        /* 当前时刻所在的整点，之后的才算“未来” */
        val nowHour = curTime.take(13)
        var start = 0
        while (start < times.length() && times.getString(start).take(13) <= nowHour) start++
        val hours = ArrayList<WxHour>()
        for (i in start until minOf(times.length(), start + 24)) {
            hours.add(
                WxHour(
                    times.getString(i).substring(11, 13).toInt(),
                    temps.optDouble(i, 0.0).roundToIntSafe(),
                    wmo(codes.optInt(i, 0)),
                    pops.optInt(i, 0)
                )
            )
        }
        val daily = root.getJSONObject("daily")
        val dTimes = daily.getJSONArray("time")
        val days = ArrayList<WxDay>()
        for (i in 0 until dTimes.length()) {
            days.add(
                WxDay(
                    dayLabel(i, dTimes.getString(i)),
                    wmo(daily.getJSONArray("weather_code").optInt(i, 0)),
                    daily.getJSONArray("temperature_2m_min").optDouble(i, 0.0).roundToIntSafe(),
                    daily.getJSONArray("temperature_2m_max").optDouble(i, 0.0).roundToIntSafe(),
                    daily.getJSONArray("precipitation_probability_max").optInt(i, 0)
                )
            )
        }
        return Forecast(
            cur.optDouble("temperature_2m", 0.0).roundToIntSafe(),
            wmo(cur.optInt("weather_code", 0)),
            beaufort(cur.optDouble("wind_speed_10m", 0.0)),
            hours,
            days,
            "Open-Meteo"
        )
    }

    private fun Double.roundToIntSafe(): Int = if (isNaN()) 0 else Math.round(this).toInt()

    fun dayLabel(i: Int, date: String): String = when (i) {
        0 -> "今天"
        1 -> "明天"
        2 -> "后天"
        else -> date.takeLast(5)
    }

    /** WMO 天气代码 */
    private fun wmo(code: Int) = when (code) {
        0 -> SUN
        1, 2 -> CLOUD
        3 -> OVERCAST
        45, 48 -> FOG
        51, 53, 55, 56, 57, 61, 80 -> RAIN_S
        63, 66, 81 -> RAIN_M
        65, 67, 82 -> RAIN_L
        71, 73, 75, 77, 85, 86 -> SNOW
        95, 96, 99 -> STORM
        else -> NONE
    }

    /** 高德的中文天气描述 */
    fun fromText(t: String) = when {
        t.contains("雷") -> STORM
        t.contains("雪") -> SNOW
        t.contains("暴雨") || t.contains("大雨") -> RAIN_L
        t.contains("中雨") -> RAIN_M
        t.contains("雨") -> RAIN_S
        t.contains("雾") || t.contains("霾") || t.contains("沙") || t.contains("尘") -> FOG
        t.contains("阴") -> OVERCAST
        t.contains("云") -> CLOUD
        t.contains("晴") -> SUN
        else -> NONE
    }

    fun beaufort(kmh: Double): Int {
        val limits = doubleArrayOf(1.0, 6.0, 12.0, 20.0, 29.0, 39.0, 50.0, 62.0, 75.0, 89.0, 103.0, 118.0)
        val i = limits.indexOfFirst { kmh < it }
        return if (i < 0) 12 else i
    }

    /** 给手机界面看的逐小时预报，一行一个 */
    fun detail(f: Forecast): String {
        val sb = StringBuilder()
        sb.append("现在 ${icon(f.kind)} ${name(f.kind)} ${f.temp}°  风力 ${f.windLevel} 级\n")
        sb.append(f.outlook()).append("\n\n")
        if (f.hours.isNotEmpty()) {
            for (h in f.hours.take(12)) {
                sb.append(String.format(Locale.US, "%02d:00  %s %-3s %3d°  降水 %d%%\n", h.hour, icon(h.kind), name(h.kind), h.temp, h.pop))
            }
            sb.append("\n")
        }
        for (d in f.days) {
            sb.append("${d.label}  ${icon(d.kind)} ${name(d.kind)}  ${d.tmin}~${d.tmax}°")
            if (d.pop > 0) sb.append("  降水 ${d.pop}%")
            sb.append("\n")
        }
        val ageMin = (SystemClock.elapsedRealtime() - f.at) / 60000
        sb.append("\n来源 ${f.source}，${if (ageMin < 1) "刚刚" else "$ageMin 分钟前"}更新")
        return sb.toString()
    }
}
