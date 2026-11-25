package com.bikehud.nav

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.util.Locale

data class LatLng(val lng: Double, val lat: Double)

data class RideStep(
    val road: String,
    val action: String,
    val startAlong: Double,
    val endAlong: Double,
    val maneuver: Int
)

data class RideRoute(
    val distanceM: Double,
    val durationSec: Double,
    val points: List<LatLng>,
    val cum: List<Double>,
    val steps: List<RideStep>
) {
    fun progress(lng: Double, lat: Double): Progress {
        if (points.size < 2) {
            return Progress(0.0, distanceM, distanceM, 7, "", distanceM)
        }
        var best = Double.MAX_VALUE
        var along = 0.0
        for (i in 0 until points.size - 1) {
            val (t, dist) = project(points[i], points[i + 1], lng, lat)
            if (dist < best) {
                best = dist
                val seg = cum[i + 1] - cum[i]
                along = cum[i] + t * seg
            }
        }
        val upcoming = steps.firstOrNull { it.endAlong > along + 8 && it.maneuver >= 2 }
        val maneuver = upcoming?.maneuver ?: 7
        val distTurn = if (upcoming != null) (upcoming.endAlong - along).coerceAtLeast(0.0) else (distanceM - along).coerceAtLeast(0.0)
        val name = when {
            upcoming == null -> "终点"
            upcoming.road.isNotBlank() -> upcoming.road
            upcoming.action.isNotBlank() -> upcoming.action
            else -> ""
        }
        return Progress(along, (distanceM - along).coerceAtLeast(0.0), distTurn, maneuver, name, best)
    }

    fun pose(along: Double): Pair<LatLng, Double> {
        if (points.isEmpty()) return LatLng(0.0, 0.0) to 0.0
        if (points.size == 1 || cum.size < 2) return points.first() to 0.0
        val target = along.coerceIn(0.0, cum.last())
        var i = 0
        while (i < cum.lastIndex - 1 && cum[i + 1] < target) i++
        val span = (cum[i + 1] - cum[i]).coerceAtLeast(0.01)
        val t = ((target - cum[i]) / span).coerceIn(0.0, 1.0)
        val a = points[i]
        val b = points[minOf(i + 1, points.lastIndex)]
        val lat = a.lat + (b.lat - a.lat) * t
        val lng = a.lng + (b.lng - a.lng) * t
        val y = kotlin.math.sin(Math.toRadians(b.lng - a.lng)) * kotlin.math.cos(Math.toRadians(b.lat))
        val x = kotlin.math.cos(Math.toRadians(a.lat)) * kotlin.math.sin(Math.toRadians(b.lat)) -
            kotlin.math.sin(Math.toRadians(a.lat)) * kotlin.math.cos(Math.toRadians(b.lat)) * kotlin.math.cos(Math.toRadians(b.lng - a.lng))
        var bearing = Math.toDegrees(kotlin.math.atan2(y, x))
        if (bearing < 0) bearing += 360.0
        return LatLng(lng, lat) to bearing
    }

    fun ahead(lng: Double, lat: Double): List<LatLng> {
        if (points.size < 2) return points
        val along = progress(lng, lat).along
        var i = 0
        while (i < cum.lastIndex - 1 && cum[i + 1] < along) i++
        val start = pose(along).first
        val out = ArrayList<LatLng>(points.size - i + 1)
        out.add(start)
        for (k in i + 1 until points.size) {
            val p = points[k]
            if (out.last().lng != p.lng || out.last().lat != p.lat) out.add(p)
        }
        return out
    }

    fun window(lng: Double, lat: Double): List<LatLng> {
        if (points.isEmpty()) return emptyList()
        val idx = points.indices.minBy { Geo.haversine(lng, lat, points[it].lng, points[it].lat) }
        var a = idx
        var b = idx
        while (a > 0 && Geo.haversine(lng, lat, points[a - 1].lng, points[a - 1].lat) < 900) a--
        while (b < points.lastIndex && Geo.haversine(lng, lat, points[b + 1].lng, points[b + 1].lat) < 900) b++
        val slice = points.subList(a, b + 1)
        if (slice.size <= 60) return slice
        val step = slice.size / 60.0
        return (0 until 60).map { slice[(it * step).toInt()] }
    }

    private fun project(a: LatLng, b: LatLng, lng: Double, lat: Double): Pair<Double, Double> {
        val lat0 = a.lat
        fun x(p: LatLng) = (p.lng - a.lng) * 111320.0 * kotlin.math.cos(Math.toRadians(lat0))
        fun y(p: LatLng) = (p.lat - a.lat) * 110540.0
        val abx = x(b)
        val aby = y(b)
        val apx = (lng - a.lng) * 111320.0 * kotlin.math.cos(Math.toRadians(lat0))
        val apy = (lat - a.lat) * 110540.0
        val ab2 = abx * abx + aby * aby
        val t = if (ab2 < 1.0) 0.0 else ((apx * abx + apy * aby) / ab2).coerceIn(0.0, 1.0)
        val dx = apx - abx * t
        val dy = apy - aby * t
        return t to kotlin.math.sqrt(dx * dx + dy * dy)
    }
}

data class Progress(
    val along: Double,
    val remain: Double,
    val distTurn: Double,
    val maneuver: Int,
    val name: String,
    val offRouteM: Double
)

object Amap {
    private const val MAP_W = 480
    private const val MAP_H = 352

    fun geocode(key: String, address: String): LatLng {
        val url = "https://restapi.amap.com/v3/geocode/geo?address=${enc(address)}&key=${enc(key)}"
        val body = getText(url)
        val root = try {
            JSONObject(body)
        } catch (_: Exception) {
            throw IllegalStateException(explain(body))
        }
        if (root.optString("status") != "1") {
            throw IllegalStateException(explain(body))
        }
        val geos = root.optJSONArray("geocodes")
        if (geos == null || geos.length() == 0) {
            throw IllegalStateException("没有搜到这个地点，请在地图上直接点选")
        }
        val loc = geos.getJSONObject(0).optString("location")
        val parts = loc.split(",")
        if (parts.size != 2) throw IllegalStateException("没有搜到这个地点，请在地图上直接点选")
        return LatLng(parts[0].toDouble(), parts[1].toDouble())
    }

    data class Place(val name: String, val detail: String, val lng: Double, val lat: Double)

    fun tips(key: String, keywords: String, near: LatLng?): List<Place> {
        if (keywords.isBlank()) return emptyList()
        val loc = if (near != null) "&location=${near.lng},${near.lat}" else ""
        val url = "https://restapi.amap.com/v3/assistant/inputtips?keywords=${enc(keywords)}&datatype=all&key=${enc(key)}$loc"
        val body = getText(url)
        val root = try {
            JSONObject(body)
        } catch (_: Exception) {
            throw IllegalStateException(explain(body))
        }
        if (root.optString("status") != "1") throw IllegalStateException(explain(body))
        val arr = root.optJSONArray("tips") ?: return emptyList()
        val out = ArrayList<Place>()
        for (i in 0 until arr.length()) {
            if (out.size >= 8) break
            val tip = arr.optJSONObject(i) ?: continue
            val location = tip.optString("location")
            if (!location.contains(",")) continue
            val xy = location.split(",")
            val lng = xy.getOrNull(0)?.toDoubleOrNull() ?: continue
            val lat = xy.getOrNull(1)?.toDoubleOrNull() ?: continue
            val name = tip.optString("name")
            if (name.isBlank()) continue
            val detail = listOf(tip.optString("district"), tip.optString("address"))
                .filter { it.isNotBlank() }
                .joinToString(" ")
            out.add(Place(name, detail, lng, lat))
        }
        return out
    }

    fun placeName(key: String, lng: Double, lat: Double): String {
        val url = "https://restapi.amap.com/v3/geocode/regeo?location=$lng,$lat&key=${enc(key)}&extensions=base"
        val body = getText(url)
        val root = try {
            JSONObject(body)
        } catch (_: Exception) {
            return "地图选点"
        }
        if (root.optString("status") != "1") return "地图选点"
        return root.optJSONObject("regeocode")?.optString("formatted_address").orEmpty().ifBlank { "地图选点" }
    }

    fun bicycle(key: String, origin: LatLng, dest: LatLng): RideRoute {
        val url = "https://restapi.amap.com/v4/direction/bicycling?origin=${origin.lng},${origin.lat}" +
            "&destination=${dest.lng},${dest.lat}&key=${enc(key)}"
        val body = getText(url)
        val root = try {
            JSONObject(body)
        } catch (_: Exception) {
            throw IllegalStateException(explain(body))
        }
        if (root.optInt("errcode", -1) != 0 || root.optString("status") == "0") {
            throw IllegalStateException(explain(body))
        }
        val paths = root.optJSONObject("data")?.optJSONArray("paths")
        if (paths == null || paths.length() == 0) {
            throw IllegalStateException("没有找到骑行路线。把目的地点在道路附近，并确认 Key 已开通骑行路径规划。")
        }
        val path = paths.getJSONObject(0)
        val stepsJson = path.getJSONArray("steps")
        val pts = ArrayList<LatLng>()
        val steps = ArrayList<RideStep>()
        var along = 0.0
        for (i in 0 until stepsJson.length()) {
            val step = stepsJson.getJSONObject(i)
            val start = along
            val poly = step.optString("polyline")
            for (pair in poly.split(";")) {
                if (!pair.contains(",")) continue
                val xy = pair.split(",")
                val p = LatLng(xy[0].toDouble(), xy[1].toDouble())
                if (pts.isEmpty() || pts.last().lng != p.lng || pts.last().lat != p.lat) pts.add(p)
            }
            val dist = step.optDouble("distance", 0.0)
            along += dist
            steps.add(
                RideStep(
                    road = step.optString("road"),
                    action = step.optString("action"),
                    startAlong = start,
                    endAlong = along,
                    maneuver = Geo.maneuverOf(step.optString("action"))
                )
            )
        }
        val cum = ArrayList<Double>(pts.size)
        var walked = 0.0
        for (i in pts.indices) {
            if (i > 0) walked += Geo.haversine(pts[i - 1].lng, pts[i - 1].lat, pts[i].lng, pts[i].lat)
            cum.add(walked)
        }
        val distance = path.optDouble("distance", along)
        val duration = path.optDouble("duration", 0.0)
        return RideRoute(distance, duration, pts, cum, steps)
    }

    data class MapIcon(val at: LatLng, val kind: Int)

    /** 高德周边兴趣点，用来在码表上写中文地名。坐标已经是 GCJ-02。 */
    fun landmarkNames(key: String, center: LatLng): List<Pair<LatLng, String>> {
        if (key.isBlank()) return emptyList()
        val url = String.format(
            Locale.US,
            "https://restapi.amap.com/v3/place/around?location=%.6f,%.6f&radius=1000&types=110000|050000|060000|080000|140000|150000&offset=20&page=1&extensions=base&key=%s",
            center.lng,
            center.lat,
            enc(key)
        )
        val root = try {
            JSONObject(getText(url))
        } catch (_: Exception) {
            return emptyList()
        }
        if (root.optString("status") != "1") return emptyList()
        val arr = root.optJSONArray("pois") ?: return emptyList()
        val out = ArrayList<Pair<LatLng, String>>()
        for (i in 0 until arr.length()) {
            val poi = arr.optJSONObject(i) ?: continue
            val name = poi.optString("name").trim()
            val loc = poi.optString("location")
            if (name.length < 2 || !loc.contains(",")) continue
            val xy = loc.split(",")
            val lng = xy.getOrNull(0)?.toDoubleOrNull() ?: continue
            val lat = xy.getOrNull(1)?.toDoubleOrNull() ?: continue
            out.add(LatLng(lng, lat) to name)
        }
        return out
    }

    /**
     * 码表只画：红绿灯(21) / 地铁站(24) / 超市(25)。
     */
    fun mapIcons(key: String, center: LatLng): List<MapIcon> {
        if (key.isBlank()) return emptyList()
        data class Q(val types: String, val keywords: String, val fixedKind: Int, val radius: Int)
        val queries = listOf(
            Q("180400", "", 21, 2000),
            Q("", "红绿灯", 21, 2000),
            Q("150500|150700", "", 24, 1800),
            Q("060400", "", 25, 1600)
        )
        val out = ArrayList<MapIcon>()
        val seen = HashSet<String>()
        for (q in queries) {
            val sb = StringBuilder("https://restapi.amap.com/v3/place/around?location=")
            sb.append(String.format(Locale.US, "%.6f,%.6f", center.lng, center.lat))
            sb.append("&radius=").append(q.radius)
            sb.append("&offset=50&page=1&extensions=base&sortrule=distance&key=").append(enc(key))
            if (q.types.isNotBlank()) sb.append("&types=").append(enc(q.types))
            if (q.keywords.isNotBlank()) sb.append("&keywords=").append(enc(q.keywords))
            val root = try {
                JSONObject(getText(sb.toString()))
            } catch (_: Exception) {
                continue
            }
            if (root.optString("status") != "1") continue
            val arr = root.optJSONArray("pois") ?: continue
            for (i in 0 until arr.length()) {
                val poi = arr.optJSONObject(i) ?: continue
                val kind = q.fixedKind
                val loc = poi.optString("location")
                if (!loc.contains(",")) continue
                val xy = loc.split(",")
                val lng = xy.getOrNull(0)?.toDoubleOrNull() ?: continue
                val lat = xy.getOrNull(1)?.toDoubleOrNull() ?: continue
                val dedupe = "$kind:${(lng * 5000).toInt()}:${(lat * 5000).toInt()}"
                if (!seen.add(dedupe)) continue
                out.add(MapIcon(LatLng(lng, lat), kind))
            }
        }
        return out
    }

    fun staticMapJpeg(key: String, center: LatLng, zoom: Int, line: List<LatLng>): ByteArray {
        val sb = StringBuilder("https://restapi.amap.com/v3/staticmap?location=")
        sb.append(String.format(Locale.US, "%.6f,%.6f", center.lng, center.lat))
        sb.append("&zoom=").append(zoom)
        sb.append("&size=").append(MAP_W).append("*").append(MAP_H)
        sb.append("&scale=1&key=").append(enc(key))
        if (line.size >= 2) {
            val body = line.joinToString(";") { String.format(Locale.US, "%.6f,%.6f", it.lng, it.lat) }
            sb.append("&paths=").append(enc("14,0xFF2F6A,1,,:$body"))
        }
        val bytes = getBytes(sb.toString())
        if (bytes.isEmpty() || bytes[0] == '{'.code.toByte()) {
            throw IllegalStateException(explain(bytes.toString(Charsets.UTF_8)))
        }
        val bitmap = BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
            ?: throw IllegalStateException("地图图片无法解码")
        val scaled = if (bitmap.width == MAP_W && bitmap.height == MAP_H) {
            bitmap
        } else {
            Bitmap.createScaledBitmap(bitmap, MAP_W, MAP_H, true).also { bitmap.recycle() }
        }
        return compress(scaled).also { scaled.recycle() }
    }

    const val width = MAP_W
    const val height = MAP_H

    private fun compress(bitmap: Bitmap): ByteArray {
        var quality = 70
        var out = ByteArray(0)
        while (quality >= 25) {
            val stream = java.io.ByteArrayOutputStream()
            bitmap.compress(Bitmap.CompressFormat.JPEG, quality, stream)
            out = stream.toByteArray()
            if (out.size <= 40000) return out
            quality -= 15
        }
        return out
    }

    fun explain(body: String): String {
        val info = try {
            val root = JSONObject(body)
            root.optString("info").ifBlank { root.optString("errmsg") }.ifBlank { root.optString("errdetail") }
        } catch (_: Exception) {
            ""
        }
        return when (info) {
            "USERKEY_PLAT_NOMATCH" -> "这个 Key 是 Android SDK 用的。请在高德控制台给它勾选「Web服务」，或新建一个 Web服务 Key，不用填 SHA1。"
            "INVALID_USER_KEY" -> "Key 无效，请检查是否完整粘贴。"
            "INVALID_USER_SCODE" -> "Key 的安全校验拦住了请求。Web服务 Key 不要限制成仅 SDK。"
            "DAILY_QUERY_OVER_LIMIT", "USER_DAILY_QUERY_OVER_LIMIT" -> "今天的高德调用次数已经用完。"
            "SERVICE_NOT_AVAILABLE" -> "这个 Key 没有开通对应服务。需要地理编码、骑行路径规划和输入提示。"
            "result are empty", "ENGINE_RESPONSE_DATA_ERROR" -> "没有找到骑行路线。请把目的地点在道路附近，并确认定位在国内。"
            else -> if (info.isNotBlank()) "高德返回：$info" else "高德请求失败"
        }
    }

    private fun enc(s: String) = URLEncoder.encode(s, "UTF-8")

    private fun getText(url: String) = getBytes(url).toString(Charsets.UTF_8)

    private fun getBytes(url: String): ByteArray {
        val conn = (URL(url).openConnection() as HttpURLConnection).apply {
            connectTimeout = 12000
            readTimeout = 20000
            setRequestProperty("User-Agent", "BikeHud/1.0")
        }
        try {
            val code = conn.responseCode
            val stream = if (code in 200..299) conn.inputStream else conn.errorStream
            val body = stream.readBytes()
            if (code !in 200..299 && (body.isEmpty() || body[0] != '{'.code.toByte())) {
                throw IllegalStateException("HTTP $code")
            }
            return body
        } finally {
            conn.disconnect()
        }
    }
}
