package com.bikehud.nav

import android.os.SystemClock
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.util.Locale

data class LatLng(val lng: Double, val lat: Double)

/** 整句就是转弯动作，不是路名。路名里带“转”（转塘路）不能算。 */
fun maneuverWord(text: String): Boolean {
    val s = text.trim()
    if (s.isEmpty() || s.length > 8) return false
    return listOf("左转", "右转", "直行", "掉头", "偏左", "偏右", "到达", "出发", "向左", "向右", "稍向")
        .any { s.contains(it) }
}

data class RideStep(
    val road: String,
    val action: String,
    val startAlong: Double,
    val endAlong: Double,
    val maneuver: Int,
    /** 这一段折线的最后一个点，用来找真正的弯心。 */
    val endIndex: Int = 0
)

data class RideRoute(
    val distanceM: Double,
    val durationSec: Double,
    val points: List<LatLng>,
    val cum: List<Double>,
    val steps: List<RideStep>,
    // End of each intermediate leg, measured on the joined polyline.
    val viaMeters: List<Double> = emptyList()
) {
    /** 路线出来之后补上，取不到高程时保持 null。 */
    @Volatile var grade: GradeProfile? = null

    class Ribbon(val points: List<LatLng>, val kind: Int)

    /** 从 along 往终点，按平路、上坡、下坡拆开，相邻段共用端点。 */
    fun ribbons(fromAlong: Double): List<Ribbon> {
        if (points.size < 2 || cum.size < 2) return emptyList()
        val from = fromAlong.coerceIn(0.0, cum.last())
        val pts = ArrayList<LatLng>()
        val alongs = ArrayList<Double>()
        pts.add(pose(from).first)
        alongs.add(from)
        var i = 0
        while (i < cum.lastIndex && cum[i + 1] < from) i++
        for (k in i + 1 until points.size) {
            val p = points[k]
            if (pts.last().lng != p.lng || pts.last().lat != p.lat) {
                pts.add(p)
                alongs.add(cum[k])
            }
        }
        if (pts.size < 2) return emptyList()
        val g = grade
        val out = ArrayList<Ribbon>()
        val acc = ArrayList<LatLng>()
        acc.add(pts[0])
        var kind = g?.kindAt(from) ?: Grade.FLAT
        for (k in 1 until pts.size) {
            val kd = g?.kindAt(alongs[k]) ?: Grade.FLAT
            acc.add(pts[k])
            if (kd != kind) {
                if (acc.size >= 2) out.add(Ribbon(acc.toList(), kind))
                acc.clear()
                acc.add(pts[k])
                kind = kd
            }
        }
        if (acc.size >= 2) out.add(Ribbon(acc.toList(), kind))
        return out
    }

    fun progress(lng: Double, lat: Double, hintAlong: Double = -1.0): Progress {
        if (points.size < 2) {
            return Progress(0.0, distanceM, distanceM, 7, "", distanceM)
        }
        var best = Double.MAX_VALUE
        var along = 0.0
        fun scan(from: Int, to: Int) {
            for (i in from until to) {
                val (t, dist) = project(points[i], points[i + 1], lng, lat)
                if (dist < best) {
                    best = dist
                    val seg = cum[i + 1] - cum[i]
                    along = cum[i] + t * seg
                }
            }
        }
        /* 只在上一次位置附近找，避免弯还没到就吸附到转过去之后的路上。 */
        if (hintAlong >= 0.0 && cum.size >= 2) {
            val lo = hintAlong - 40.0
            val hi = hintAlong + 16.0
            var from = 0
            while (from < points.size - 2 && cum[from + 1] < lo) from++
            var to = from + 1
            while (to < points.size - 1 && cum[to] <= hi) to++
            scan(from, to)
            val localBest = best
            val localAlong = along
            if (best > 55.0) {
                best = Double.MAX_VALUE
                scan(0, points.size - 1)
                if (along > hintAlong + 30.0 && localBest < 80.0) {
                    best = localBest
                    along = localAlong
                }
            }
        } else {
            scan(0, points.size - 1)
        }
        /* 转到弯心就换下一条。高德分段终点经常在弯心前面，换提示的点用弯心，不再往后多留。 */
        val nextIdx = steps.indexOfFirst { holdPast(it) > along }
        val next = steps.getOrNull(nextIdx)
        var turn: RideStep? = null
        if (nextIdx >= 0) {
            for (i in nextIdx until steps.size) {
                if (steps[i].maneuver in 2..6) {
                    turn = steps[i]
                    break
                }
            }
        }
        val turnAt = if (turn != null) cornerAlong(turn) else 0.0
        /* 下一条指令如果就是转弯，才把它当成当前提示；前面的直行要先走完。
         * 和弯心落在同一处（25 米内）的直行不算另一个路口。 */
        val upcoming = when {
            next == null -> null
            turn != null && (next.maneuver in 2..6 || next.endAlong >= turnAt - 25.0) -> turn
            else -> next
        }
        val after = if (upcoming == null) null else steps.firstOrNull { it.endAlong > upcoming.endAlong + 8 && it.maneuver >= 2 }
        val nextManeuver = when {
            upcoming == null -> 0
            after != null && after.endAlong - upcoming.endAlong < 300 -> after.maneuver
            after == null && upcoming.maneuver in 2..6 && distanceM - upcoming.endAlong < 300 -> 7
            else -> 0
        }
        val maneuver = upcoming?.maneuver ?: 7
        val cueAt = when {
            upcoming == null -> distanceM
            upcoming.maneuver in 2..6 -> cornerAlong(upcoming)
            else -> upcoming.endAlong
        }
        val distTurn = (cueAt - along).coerceAtLeast(0.0)
        val road = upcoming?.road?.trim().orEmpty()
        val action = upcoming?.action?.trim().orEmpty()
        /* 路名只用路。动作词（左转）会在中间路口被改成直行，不能再拿来当文字。 */
        val name = when {
            upcoming == null -> "终点"
            road.isNotBlank() && !maneuverWord(road) -> road
            maneuver == 1 -> "直行"
            action.isNotBlank() -> action
            else -> ""
        }
        val signManeuver = turn?.maneuver ?: 0
        /* 过了弯心就变成负数，转向牌不再画，当前提示也已经换成下一条。 */
        val signDist = if (turn != null) turnAt - along else -1.0
        return Progress(along, (distanceM - along).coerceAtLeast(0.0), distTurn, maneuver, name, best, nextManeuver, signManeuver, signDist)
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

    /** 转弯到弯心就换，避免过弯后距离被压成 0 还留着旧提示；直行过了路口再留一小段。 */
    private fun holdPast(step: RideStep): Double {
        return if (step.maneuver in 2..6) cornerAlong(step) else step.endAlong + 18.0
    }

    /**
     * 分段终点常常停在路口前面。在终点前后找折线转得最狠的那个点，当作真正的弯心。
     */
    private fun cornerAlong(step: RideStep): Double {
        if (step.maneuver !in 2..6 || points.size < 3 || cum.size < 3) return step.endAlong
        val last = points.lastIndex - 1
        if (last < 1) return step.endAlong
        var i = step.endIndex.coerceIn(1, last)
        while (i > 1 && step.endAlong - cum[i] < 25.0) i--
        var near = -1
        var nearAng = 0.0
        var far = -1
        var farAng = 0.0
        while (i <= last && cum[i] - step.endAlong < 120.0) {
            val ang = vertexAngle(i)
            if (kotlin.math.abs(cum[i] - step.endAlong) <= 35.0 && ang > nearAng) {
                nearAng = ang
                near = i
            }
            if (ang > farAng) {
                farAng = ang
                far = i
            }
            i++
        }
        val pick = when {
            nearAng >= 22.0 -> near
            farAng >= 22.0 -> far
            else -> -1
        }
        return if (pick >= 0) cum[pick] else step.endAlong
    }

    private fun vertexAngle(i: Int): Double {
        if (i < 1 || i >= points.lastIndex) return 0.0
        val a = points[i - 1]
        val b = points[i]
        val c = points[i + 1]
        fun east(p: LatLng, q: LatLng) = (q.lng - p.lng) * kotlin.math.cos(Math.toRadians(p.lat))
        fun north(p: LatLng, q: LatLng) = q.lat - p.lat
        val a1 = kotlin.math.atan2(east(a, b), north(a, b))
        val a2 = kotlin.math.atan2(east(b, c), north(b, c))
        var deg = Math.toDegrees(a2 - a1)
        while (deg > 180.0) deg -= 360.0
        while (deg < -180.0) deg += 360.0
        return kotlin.math.abs(deg)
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
    val offRouteM: Double,
    val nextManeuver: Int = 0,
    /** 前方真正要转弯的动作，2..6；没有则为 0。界面在中间路口显示直行时，牌子仍用这个。 */
    val signManeuver: Int = 0,
    /** 沿路线到转弯路口的距离，米；没有则为 -1。 */
    val signDist: Double = -1.0
)

object Amap {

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

    /** 高德天气：实况加 4 天逐日预报，没有逐小时数据。 */
    fun weather(key: String, lng: Double, lat: Double): Forecast {
        val regeo = JSONObject(getText("https://restapi.amap.com/v3/geocode/regeo?location=$lng,$lat&key=${enc(key)}&extensions=base"))
        if (regeo.optString("status") != "1") throw IllegalStateException(explain(regeo.toString()))
        val adcode = regeo.optJSONObject("regeocode")?.optJSONObject("addressComponent")?.optString("adcode").orEmpty()
        if (adcode.isBlank()) throw IllegalStateException("这里查不到行政区，无法获取天气")
        val base = "https://restapi.amap.com/v3/weather/weatherInfo?city=$adcode&key=${enc(key)}"
        val live = JSONObject(getText("$base&extensions=base"))
        if (live.optString("status") != "1") throw IllegalStateException(explain(live.toString()))
        val now = live.getJSONArray("lives").getJSONObject(0)
        val all = JSONObject(getText("$base&extensions=all"))
        val casts = all.optJSONArray("forecasts")?.optJSONObject(0)?.optJSONArray("casts")
        val days = ArrayList<WxDay>()
        if (casts != null) {
            for (i in 0 until casts.length()) {
                val c = casts.getJSONObject(i)
                val day = Weather.fromText(c.optString("dayweather"))
                val night = Weather.fromText(c.optString("nightweather"))
                days.add(
                    WxDay(
                        Weather.dayLabel(i, c.optString("date")),
                        maxOf(day, night).takeIf { Weather.wet(it) } ?: day,
                        c.optString("nighttemp").toIntOrNull() ?: 0,
                        c.optString("daytemp").toIntOrNull() ?: 0,
                        0
                    )
                )
            }
        }
        val wind = now.optString("windpower").filter { it.isDigit() }.takeLast(2).toIntOrNull() ?: 0
        return Forecast(
            now.optString("temperature").toIntOrNull() ?: 0,
            Weather.fromText(now.optString("weather")),
            wind.coerceIn(0, 12),
            emptyList(),
            days,
            "高德"
        )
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
        val ends = ArrayList<Int>()
        for (i in 0 until stepsJson.length()) {
            val step = stepsJson.getJSONObject(i)
            var last = if (pts.isEmpty()) 0 else pts.lastIndex
            val poly = step.optString("polyline")
            for (pair in poly.split(";")) {
                if (!pair.contains(",")) continue
                val xy = pair.split(",")
                val p = LatLng(xy[0].toDouble(), xy[1].toDouble())
                if (pts.isEmpty() || pts.last().lng != p.lng || pts.last().lat != p.lat) pts.add(p)
                last = pts.lastIndex
            }
            ends.add(last)
            steps.add(
                RideStep(
                    road = step.optString("road"),
                    action = step.optString("action"),
                    startAlong = 0.0,
                    endAlong = 0.0,
                    maneuver = Geo.maneuverOf(step.optString("action")),
                    endIndex = last
                )
            )
        }
        val cum = ArrayList<Double>(pts.size)
        var walked = 0.0
        for (i in pts.indices) {
            if (i > 0) walked += Geo.haversine(pts[i - 1].lng, pts[i - 1].lat, pts[i].lng, pts[i].lat)
            cum.add(walked)
        }
        /* 高德的分段距离和折线长度会对不齐，用折线里程，弯心才落在路口上。 */
        if (cum.isNotEmpty()) {
            val last = cum.lastIndex
            for (i in steps.indices) {
                val endAt = ends[i].coerceIn(0, last)
                val startAt = if (i == 0) 0.0 else cum[ends[i - 1].coerceIn(0, last)]
                steps[i] = steps[i].copy(startAlong = startAt, endAlong = cum[endAt])
            }
        }
        val distance = cum.lastOrNull() ?: path.optDouble("distance", 0.0)
        val duration = path.optDouble("duration", 0.0)
        return RideRoute(distance, duration, pts, cum, steps)
    }

    /** 骑行接口没有途径点，按顺序把每一段接起来。最后一点是终点。 */
    fun bicycleThrough(key: String, origin: LatLng, stops: List<LatLng>): RideRoute {
        if (stops.isEmpty()) throw IllegalStateException("没有目的地")
        if (stops.size == 1) return bicycle(key, origin, stops[0])
        var from = origin
        val parts = ArrayList<RideRoute>()
        for (stop in stops) {
            val leg = bicycle(key, from, stop)
            if (leg.points.size >= 2) parts.add(leg)
            from = stop
        }
        if (parts.isEmpty()) throw IllegalStateException("没有找到骑行路线。把目的地点在道路附近。")
        if (parts.size == 1) return parts[0]
        return joinRoutes(parts)
    }

    private fun joinRoutes(parts: List<RideRoute>): RideRoute {
        val pts = ArrayList<LatLng>()
        val steps = ArrayList<RideStep>()
        var duration = 0.0
        val legEnds = ArrayList<Int>()
        for (part in parts) {
            val skip = if (pts.isNotEmpty() && part.points.isNotEmpty() &&
                pts.last().lng == part.points.first().lng && pts.last().lat == part.points.first().lat
            ) 1 else 0
            val startIndex = pts.size
            for (i in skip until part.points.size) pts.add(part.points[i])
            for (step in part.steps) {
                steps.add(step.copy(endIndex = startIndex + (step.endIndex - skip)))
            }
            legEnds.add(pts.lastIndex)
            duration += part.durationSec
        }
        val cum = ArrayList<Double>(pts.size)
        var walked = 0.0
        for (i in pts.indices) {
            if (i > 0) walked += Geo.haversine(pts[i - 1].lng, pts[i - 1].lat, pts[i].lng, pts[i].lat)
            cum.add(walked)
        }
        if (cum.isNotEmpty()) {
            val last = cum.lastIndex
            for (i in steps.indices) {
                val endAt = steps[i].endIndex.coerceIn(0, last)
                val startAt = if (i == 0) 0.0 else cum[steps[i - 1].endIndex.coerceIn(0, last)]
                steps[i] = steps[i].copy(startAlong = startAt, endAlong = cum[endAt], endIndex = endAt)
            }
        }
        return RideRoute(cum.lastOrNull() ?: 0.0, duration, pts, cum, steps, legEnds.dropLast(1).map { cum[it] })
    }

    /** 驾车路线的一段：折线、这段里的红绿灯个数、段尾是否转弯。 */
    class DriveStep(val poly: List<LatLng>, val lights: Int, val turn: Boolean)

    /**
     * 高德不提供红绿灯坐标，只有驾车路线会给每段的红绿灯个数。
     * 沿骑行路线取途经点规划驾车路线，让它尽量走同一条路，再由 RouteFeatures 把个数落到路口上。
     */
    fun driveSteps(key: String, route: RideRoute): List<DriveStep> {
        val end = route.cum.lastOrNull() ?: return emptyList()
        if (end < 50) return emptyList()
        val out = ArrayList<DriveStep>()
        val chunk = 9000.0
        var from = 0.0
        while (from < end - 1) {
            val to = minOf(end, from + chunk)
            val n = ((to - from) / 500.0).toInt().coerceIn(0, 16)
            val ways = (1..n).map { route.pose(from + (to - from) * it / (n + 1)).first }
            out.addAll(driveChunk(key, route.pose(from).first, route.pose(to).first, ways))
            from = to
        }
        return out
    }

    private fun driveChunk(key: String, a: LatLng, b: LatLng, ways: List<LatLng>): List<DriveStep> {
        val wp = if (ways.isEmpty()) "" else "&waypoints=" + enc(ways.joinToString(";") { fmt(it) })
        val url = "https://restapi.amap.com/v5/direction/driving?origin=${fmt(a)}&destination=${fmt(b)}$wp" +
            "&strategy=2&show_fields=cost,navi,polyline&key=${enc(key)}"
        val body = getText(url)
        val root = try {
            JSONObject(body)
        } catch (_: Exception) {
            throw IllegalStateException(explain(body))
        }
        if (root.optString("status") != "1") throw IllegalStateException(explain(body))
        val steps = root.optJSONObject("route")?.optJSONArray("paths")?.optJSONObject(0)?.optJSONArray("steps")
            ?: return emptyList()
        val out = ArrayList<DriveStep>()
        for (i in 0 until steps.length()) {
            val s = steps.optJSONObject(i) ?: continue
            val poly = s.optString("polyline").split(";").mapNotNull { pair ->
                val xy = pair.split(",")
                val lng = xy.getOrNull(0)?.toDoubleOrNull() ?: return@mapNotNull null
                val lat = xy.getOrNull(1)?.toDoubleOrNull() ?: return@mapNotNull null
                LatLng(lng, lat)
            }
            if (poly.size < 2) continue
            val lights = s.optJSONObject("cost")?.optString("traffic_lights")?.toIntOrNull() ?: 0
            val action = s.optJSONObject("navi")?.optString("action").orEmpty()
            val turn = action.contains("转") || action.contains("掉头")
            out.add(DriveStep(poly, lights, turn))
        }
        return out
    }

    private fun fmt(p: LatLng) = String.format(Locale.US, "%.6f,%.6f", p.lng, p.lat)

    /** 矩形内的高德兴趣点，坐标已经是 GCJ-02。a 是西南角，b 是东北角。 */
    fun polygonPois(key: String, a: LatLng, b: LatLng, types: String, pages: Int): List<Spot> {
        val out = ArrayList<Spot>()
        for (page in 1..pages) {
            val url = String.format(
                Locale.US,
                "https://restapi.amap.com/v3/place/polygon?polygon=%.6f,%.6f|%.6f,%.6f&types=%s&offset=25&page=%d&extensions=base&key=%s",
                a.lng, b.lat, b.lng, a.lat, enc(types), page, enc(key)
            )
            val body = getText(url)
            val root = try {
                JSONObject(body)
            } catch (_: Exception) {
                throw IllegalStateException(explain(body))
            }
            if (root.optString("status") != "1") throw IllegalStateException(explain(body))
            val arr = root.optJSONArray("pois") ?: break
            for (i in 0 until arr.length()) {
                val poi = arr.optJSONObject(i) ?: continue
                val code = poi.optString("typecode").substringBefore("|")
                val type = poiType(code) ?: continue
                val loc = poi.optString("location").split(",")
                val lng = loc.getOrNull(0)?.toDoubleOrNull() ?: continue
                val lat = loc.getOrNull(1)?.toDoubleOrNull() ?: continue
                var name = OsmStore.cleanName(poi.optString("name"))
                if (type == Poi.SUBWAY && name.isNotEmpty() && !name.endsWith("站")) name += "站"
                out.add(Spot(type, 0, Geo.e7(lng), Geo.e7(lat), name))
            }
            if (arr.length() < 25) break
        }
        return out
    }

    private fun poiType(code: String): Int? = when {
        code.startsWith("1804") -> Poi.LIGHT
        code == "180101" || code == "180102" -> Poi.CAMERA
        code.startsWith("1505") -> Poi.SUBWAY
        code.startsWith("1507") -> Poi.BUS
        code.startsWith("0604") || code.startsWith("0601") -> Poi.MARKET
        code.startsWith("0602") -> Poi.STORE
        code.startsWith("2003") -> Poi.TOILET
        code.startsWith("0101") -> Poi.FUEL
        code.startsWith("0901") -> Poi.HOSPITAL
        code.startsWith("11") -> Poi.SIGHT
        code.startsWith("1412") -> Poi.SCHOOL
        else -> null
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
            "CUQPS_HAS_EXCEEDED_THE_LIMIT", "CKQPS_HAS_EXCEEDED_THE_LIMIT", "CQPS_HAS_EXCEEDED_THE_LIMIT",
            "ACCESS_TOO_FREQUENT" -> "高德请求太频繁，稍后自动重试"
            "SERVICE_NOT_AVAILABLE" -> "这个 Key 没有开通对应服务。需要地理编码、骑行路径规划和输入提示。"
            "result are empty", "ENGINE_RESPONSE_DATA_ERROR" -> "没有找到骑行路线。请把目的地点在道路附近，并确认定位在国内。"
            else -> if (info.isNotBlank()) "高德返回：$info" else "高德请求失败"
        }
    }

    private fun enc(s: String) = URLEncoder.encode(s, "UTF-8")

    /** 当天配额用完，重试也没用。 */
    class QuotaError(message: String) : IllegalStateException(message)

    /** 个人 Key 每秒只允许几次请求；所有接口共用这个间隔。 */
    private const val GAP_MS = 380L
    private val gate = Object()
    private var nextAt = 0L

    private fun pace(extra: Long = 0L) {
        val wait: Long
        synchronized(gate) {
            val now = SystemClock.elapsedRealtime()
            val at = maxOf(now, nextAt) + extra
            nextAt = at + GAP_MS
            wait = at - now
        }
        if (wait > 0) Thread.sleep(wait)
    }

    private fun overQps(body: String) =
        body.contains("QPS_HAS_EXCEEDED_THE_LIMIT") || body.contains("ACCESS_TOO_FREQUENT")

    private fun overDaily(body: String) =
        body.contains("DAILY_QUERY_OVER_LIMIT") || body.contains("USER_DAILY_QUERY_OVER_LIMIT")

    private fun getText(url: String): String {
        var body = ""
        for (attempt in 0 until 4) {
            pace(if (attempt == 0) 0L else 900L * attempt)
            body = getBytes(url).toString(Charsets.UTF_8)
            if (overDaily(body)) throw QuotaError(explain(body))
            if (!overQps(body)) return body
        }
        return body
    }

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
