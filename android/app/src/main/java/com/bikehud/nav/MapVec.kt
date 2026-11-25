package com.bikehud.nav

import org.json.JSONArray
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.util.Locale
import kotlin.math.cos
import kotlin.math.roundToInt

/**
 * 把道路、街区、水系、建筑和地名收成一帧坐标。
 * 采样点沿整条路线排开，并一定包含终点，避免走到终点后变成空白。
 */
object MapVec {
    class Packet(
        val payload: ByteArray,
        val ways: Int,
        val points: Int,
        val basemap: Boolean
    )

    fun build(center: LatLng, route: RideRoute?, amapKey: String): Packet {
        val spots = samples(center, route)
        val elements = fetchElements(spots)
        val icons = ArrayList<Amap.MapIcon>()
        if (amapKey.isNotBlank()) {
            /* 只在当前位置与前方一点拉 POI，加快下载；红绿灯优先多 spot */
            val iconSpots = ArrayList<LatLng>()
            iconSpots.add(center)
            if (spots.size > 1) iconSpots.add(spots[minOf(1, spots.lastIndex)])
            if (spots.size > 3) iconSpots.add(spots[spots.size / 2])
            for (spot in iconSpots.distinctBy { "${(it.lng * 200).toInt()},${(it.lat * 200).toInt()}" }) {
                try {
                    icons.addAll(Amap.mapIcons(amapKey, spot))
                } catch (_: Exception) {
                }
            }
        }
        return pack(center, route, elements, emptyList(), icons)
    }

    /** 仅路线，立刻发到码表，等完整底图。 */
    fun buildRouteOnly(center: LatLng, route: RideRoute?): Packet {
        val buf = java.io.ByteArrayOutputStream(2048)
        var roads = 0
        var stored = 0
        val line = routeSlice(route, center)
        if (line.size >= 2) {
            var start = 0
            while (start < line.size - 1 && roads < 40) {
                val n = minOf(40, line.size - start)
                if (n < 2) break
                if (!emit(buf, CLS_ROUTE, line.subList(start, start + n))) break
                roads++
                stored += n
                if (start + n >= line.size) break
                start += n - 1
            }
        }
        return Packet(buf.toByteArray(), roads, stored, roads > 0)
    }

    private class Shape(val cls: Int, val pts: List<Pair<Double, Double>>, val near: Double)

    private fun samples(center: LatLng, route: RideRoute?): List<LatLng> {
        val out = ArrayList<LatLng>()
        out.add(center)
        if (route == null || route.points.size < 2 || route.cum.size < 2) return out
        val along = route.progress(center.lng, center.lat).along
        val end = route.cum.last()
        var dist = along + 900.0
        var n = 0
        while (dist < end - 150 && n < 6) {
            out.add(route.pose(dist.coerceAtMost(end)).first)
            dist += 1000.0
            n++
        }
        val dest = route.points.last()
        val far = Geo.haversine(center.lng, center.lat, dest.lng, dest.lat)
        if (far < 24000 && out.none { Geo.haversine(it.lng, it.lat, dest.lng, dest.lat) < 450 }) {
            out.add(dest)
        }
        return out
    }

    private fun fetchElements(spots: List<LatLng>): JSONArray? {
        val queries = listOf(query(spots, true), query(spots, false))
        for ((index, q) in queries.withIndex()) {
            for (endpoint in ENDPOINTS) {
                try {
                    val root = JSONObject(post(endpoint, q))
                    val elements = root.optJSONArray("elements") ?: continue
                    val remark = root.optString("remark")
                    if (remark.contains("error", true) && elements.length() == 0) {
                        throw IllegalStateException("路网服务暂时不可用")
                    }
                    return elements
                } catch (e: Exception) {
                    if (e.message == "这一带路网太大" && index == 0) break
                }
            }
        }
        return null
    }

    private fun query(spots: List<LatLng>, buildings: Boolean): String {
        val sb = StringBuilder("[out:json][timeout:20];(")
        for (spot in spots) {
            val wgs = Geo.gcjToWgs(spot.lng, spot.lat)
            val lat = String.format(Locale.US, "%.5f", wgs.lat)
            val lon = String.format(Locale.US, "%.5f", wgs.lng)
            sb.append("way[\"highway\"](around:800,$lat,$lon);")
            sb.append("way[\"natural\"=\"water\"](around:900,$lat,$lon);")
            sb.append("way[\"waterway\"](around:900,$lat,$lon);")
            sb.append("way[\"leisure\"~\"park|garden|pitch|playground\"](around:800,$lat,$lon);")
            sb.append("way[\"landuse\"~\"grass|forest|meadow|recreation_ground|residential|commercial\"](around:800,$lat,$lon);")
            if (buildings) sb.append("way[\"building\"](around:420,$lat,$lon);")
            /* OSM 红绿灯；地名节点不拉，屏上不叠汉字且能加快 Overpass */
            sb.append("node[\"highway\"=\"traffic_signals\"](around:1000,$lat,$lon);")
        }
        sb.append(");out geom;")
        return sb.toString()
    }

    private fun pack(
        center: LatLng,
        route: RideRoute?,
        elements: JSONArray?,
        amapNames: List<Pair<LatLng, String>>,
        amapIcons: List<Amap.MapIcon>
    ): Packet {
        val cosLat = cos(Math.toRadians(center.lat))
        val shapes = ArrayList<Shape>()
        val labels = ArrayList<Triple<Double, Double, String>>()
        val osmIcons = ArrayList<Triple<Double, Double, Int>>()
        if (elements != null) {
            for (i in 0 until elements.length()) {
                val el = elements.optJSONObject(i) ?: continue
                when (el.optString("type")) {
                    "node" -> readNode(el, center, cosLat, labels, osmIcons)
                    "way" -> readWay(el, center, cosLat, shapes)
                }
            }
        }
        for ((at, name) in amapNames) {
            val (e, n) = meters(at, center, cosLat)
            if (e * e + n * n < 24000.0 * 24000.0) labels.add(Triple(e, n, name))
        }
        val iconPts = ArrayList<Triple<Double, Double, Int>>()
        val iconSeen = HashSet<String>()
        fun addIcon(e: Double, n: Double, kind: Int) {
            if (e * e + n * n >= 24000.0 * 24000.0) return
            val key = "$kind:${(e / 8).roundToInt()}:${(n / 8).roundToInt()}"
            if (!iconSeen.add(key)) return
            iconPts.add(Triple(e, n, kind))
        }
        for ((e, n, kind) in osmIcons) addIcon(e, n, kind)
        for (icon in amapIcons) {
            val (e, n) = meters(icon.at, center, cosLat)
            addIcon(e, n, icon.kind)
        }
        val dest = route?.points?.lastOrNull()?.let { meters(it, center, cosLat) }
        val blocks = pick(shapes, CLS_BLOCK, 36, 24, dest)
        val parks = pick(shapes, CLS_PARK, 40, 24, dest)
        val waters = pick(shapes, CLS_WATER, 24, 16, dest)
        val streams = pick(shapes, CLS_STREAM, 30, 16, dest)
        val buildings = pick(shapes, CLS_BUILDING, 140, 80, dest)
        val majors = pick(shapes, CLS_MAJOR, 80, 40, dest)
        val streets = pick(shapes, CLS_STREET, 140, 70, dest)
        val minors = pick(shapes, CLS_MINOR, 80, 40, dest)
        val chosen = blocks + parks + waters + streams + buildings + majors + streets + minors
        val buf = java.io.ByteArrayOutputStream(8192)
        var roads = 0
        var stored = 0
        var basemap = false
        /* 路线最先写入，保证屏上先有导航线 */
        val line = routeSlice(route, center)
        if (line.size >= 2) {
            var start = 0
            while (start < line.size - 1) {
                val n = minOf(40, line.size - start)
                if (n < 2) break
                if (!emit(buf, CLS_ROUTE, line.subList(start, start + n))) break
                roads++
                stored += n
                if (start + n >= line.size) break
                start += n - 1
            }
        }
        for (shape in chosen) {
            if (roads >= 560 || stored >= 3600) break
            val area = shape.cls == CLS_BUILDING || shape.cls == CLS_PARK || shape.cls == CLS_WATER || shape.cls == CLS_BLOCK
            val eps = when (shape.cls) {
                CLS_MAJOR -> 5.0
                CLS_STREET -> 6.0
                CLS_MINOR, CLS_STREAM -> 8.0
                else -> 10.0
            }
            val parts = if (area) listOf(shape.pts) else chains(shape.pts, 22000.0)
            for (part in parts) {
                var q = quantize(simplify(part, eps))
                if (area && q.size > 24) q = decimate(q, 24)
                if (q.size < 2) continue
                var start = 0
                while (start < q.size - 1 && roads < 560 && stored < 3800) {
                    val n = minOf(if (area) q.size else 40, q.size - start)
                    if (n < 2) break
                    val slice = q.subList(start, start + n)
                    if (!emit(buf, shape.cls, slice)) break
                    roads++
                    stored += slice.size
                    basemap = true
                    if (area || start + n >= q.size) break
                    start += n - 1
                }
            }
        }
        /* 先写图标（红绿灯优先），再写少量地名；屏上不叠地名，但保留不占图标名额 */
        val icons = iconPts
            .filter { it.third == 21 || it.third == 24 || it.third == 25 }
            .sortedWith(
                compareBy<Triple<Double, Double, Int>> {
                    when (it.third) {
                        21 -> 0
                        24 -> 1
                        else -> 2
                    }
                }.thenBy { it.first * it.first + it.second * it.second }
            )
            .take(64)
        for ((e, n, kind) in icons) {
            if (buf.size() + 7 > 47000 || roads >= 630) break
            buf.write(kind)
            buf.write(1)
            putI16(buf, e.roundToInt())
            putI16(buf, n.roundToInt())
            buf.write(0)
            roads++
            basemap = true
        }
        return Packet(buf.toByteArray(), roads, stored, basemap)
    }

    private fun pick(all: List<Shape>, cls: Int, nearBike: Int, nearDest: Int, dest: Pair<Double, Double>?): List<Shape> {
        val src = all.filter { it.cls == cls }
        val bike = src.sortedBy { it.near }.take(nearBike)
        if (dest == null) return bike
        val around = src.filter { dist2(it.pts, dest) < 950.0 * 950.0 }
            .sortedBy { dist2(it.pts, dest) }
            .take(nearDest)
        val out = LinkedHashSet<Shape>()
        out.addAll(bike)
        out.addAll(around)
        return out.toList()
    }

    private fun readNode(
        el: JSONObject,
        center: LatLng,
        cosLat: Double,
        labels: MutableList<Triple<Double, Double, String>>,
        icons: MutableList<Triple<Double, Double, Int>>
    ) {
        val tags = el.optJSONObject("tags") ?: return
        val lat = el.optDouble("lat", Double.NaN)
        val lon = el.optDouble("lon", Double.NaN)
        if (lat.isNaN() || lon.isNaN()) return
        val gcj = Geo.wgsToGcj(lon, lat)
        val (e, n) = meters(gcj, center, cosLat)
        if (e * e + n * n > 20000.0 * 20000.0) return
        if (tags.optString("highway") == "traffic_signals") {
            icons.add(Triple(e, n, 21))
            return
        }
        val name = tags.optString("name").ifBlank { tags.optString("name:zh") }.trim()
        if (name.length < 2) return
        labels.add(Triple(e, n, name))
    }

    private fun readWay(el: JSONObject, center: LatLng, cosLat: Double, shapes: MutableList<Shape>) {
        val tags = el.optJSONObject("tags") ?: return
        val geom = el.optJSONArray("geometry") ?: return
        val pts = ArrayList<Pair<Double, Double>>(geom.length())
        for (k in 0 until geom.length()) {
            val p = geom.optJSONObject(k) ?: continue
            val lat = p.optDouble("lat", Double.NaN)
            val lon = p.optDouble("lon", Double.NaN)
            if (lat.isNaN() || lon.isNaN()) continue
            val gcj = Geo.wgsToGcj(lon, lat)
            pts.add(meters(gcj, center, cosLat))
        }
        if (pts.size < 2) return
        val kind = kindOf(tags) ?: return
        val drawn = if (kind == CLS_BUILDING) bbox(pts, 8.0, 180.0) else pts
        if (drawn.size < 2) return
        val span = spanOf(drawn)
        val limit = when (kind) {
            CLS_BUILDING -> 180.0
            CLS_BLOCK -> 900.0
            else -> 2200.0
        }
        if (span > limit) return
        shapes.add(Shape(kind, drawn, dist2(drawn, 0.0 to 0.0)))
    }

    private fun kindOf(tags: JSONObject): Int? {
        val highway = tags.optString("highway")
        if (highway.isNotBlank()) {
            if (highway !in HIGHWAYS) return null
            return clsOf(highway)
        }
        if (tags.optString("building").isNotBlank() && tags.optString("building") != "no") return CLS_BUILDING
        val natural = tags.optString("natural")
        val waterway = tags.optString("waterway")
        if (natural == "water" || natural == "bay" || waterway == "riverbank") return CLS_WATER
        if (waterway.isNotBlank() && waterway != "dam") return CLS_STREAM
        val leisure = tags.optString("leisure")
        val landuse = tags.optString("landuse")
        if (leisure in GREEN || landuse in GREEN) return CLS_PARK
        if (landuse == "residential" || landuse == "commercial" || landuse == "retail") return CLS_BLOCK
        return null
    }

    private fun bbox(pts: List<Pair<Double, Double>>, minSize: Double, maxSize: Double): List<Pair<Double, Double>> {
        var minE = pts[0].first
        var maxE = minE
        var minN = pts[0].second
        var maxN = minN
        for (p in pts) {
            if (p.first < minE) minE = p.first
            if (p.first > maxE) maxE = p.first
            if (p.second < minN) minN = p.second
            if (p.second > maxN) maxN = p.second
        }
        if (maxE - minE < minSize && maxN - minN < minSize) return emptyList()
        if (maxE - minE > maxSize || maxN - minN > maxSize) return emptyList()
        return listOf(minE to maxN, maxE to maxN, maxE to minN, minE to minN)
    }

    private fun spanOf(pts: List<Pair<Double, Double>>): Double {
        var minE = pts[0].first
        var maxE = minE
        var minN = pts[0].second
        var maxN = minN
        for (p in pts) {
            if (p.first < minE) minE = p.first
            if (p.first > maxE) maxE = p.first
            if (p.second < minN) minN = p.second
            if (p.second > maxN) maxN = p.second
        }
        val w = maxE - minE
        val h = maxN - minN
        return if (w > h) w else h
    }

    private fun routeSlice(route: RideRoute?, center: LatLng): List<Pair<Int, Int>> {
        if (route == null || route.points.size < 2 || route.cum.size < 2) return emptyList()
        val along = route.progress(center.lng, center.lat).along
        val end = route.cum.last()
        val from = (along - 600.0).coerceAtLeast(0.0)
        val to = end
        val cosLat = cos(Math.toRadians(center.lat))
        val raw = ArrayList<Pair<Double, Double>>()
        fun add(p: LatLng) {
            val m = meters(p, center, cosLat)
            if (m.first * m.first + m.second * m.second < 26000.0 * 26000.0) raw.add(m)
        }
        add(route.pose(from).first)
        for (i in route.points.indices) {
            val d = route.cum.getOrElse(i) { 0.0 }
            if (d in from..to) add(route.points[i])
        }
        add(route.pose(to).first)
        var q = quantize(simplify(raw, 4.0))
        if (q.size > 240) q = quantize(simplify(raw, 12.0))
        return q
    }

    private fun emit(buf: java.io.ByteArrayOutputStream, cls: Int, pts: List<Pair<Int, Int>>): Boolean {
        if (pts.size < 2 || pts.size > 40) return false
        if (buf.size() + 2 + pts.size * 4 > 47000) return false
        buf.write(cls)
        buf.write(pts.size)
        for ((e, n) in pts) {
            putI16(buf, e)
            putI16(buf, n)
        }
        return true
    }

    private fun meters(p: LatLng, center: LatLng, cosLat: Double): Pair<Double, Double> {
        val e = (p.lng - center.lng) * 111320.0 * cosLat
        val n = (p.lat - center.lat) * 110540.0
        return e to n
    }

    private fun dist2(pts: List<Pair<Double, Double>>, origin: Pair<Double, Double>): Double {
        var best = Double.MAX_VALUE
        val ox = origin.first
        val oy = origin.second
        for (p in pts) {
            val dx = p.first - ox
            val dy = p.second - oy
            val d = dx * dx + dy * dy
            if (d < best) best = d
        }
        return best
    }

    private fun chains(pts: List<Pair<Double, Double>>, radius: Double): List<List<Pair<Double, Double>>> {
        val limit = radius * radius
        val out = ArrayList<List<Pair<Double, Double>>>()
        var cur = ArrayList<Pair<Double, Double>>()
        for (p in pts) {
            if (p.first * p.first + p.second * p.second > limit) {
                if (cur.size >= 2) out.add(cur)
                cur = ArrayList()
            } else {
                cur.add(p)
            }
        }
        if (cur.size >= 2) out.add(cur)
        return out
    }

    private fun simplify(src: List<Pair<Double, Double>>, eps: Double): List<Pair<Double, Double>> {
        if (src.size < 3) return src
        val keep = BooleanArray(src.size)
        keep[0] = true
        keep[src.lastIndex] = true
        val limit = eps * eps
        fun mark(a: Int, b: Int) {
            if (b <= a + 1) return
            val ax = src[a].first
            val ay = src[a].second
            val dx = src[b].first - ax
            val dy = src[b].second - ay
            val len2 = dx * dx + dy * dy
            var max = 0.0
            var idx = a
            for (i in a + 1 until b) {
                val px = src[i].first
                val py = src[i].second
                val dist = if (len2 < 1e-6) {
                    val ex = px - ax
                    val ey = py - ay
                    ex * ex + ey * ey
                } else {
                    val t = ((px - ax) * dx + (py - ay) * dy) / len2
                    val cx = ax + dx * t
                    val cy = ay + dy * t
                    val ex = px - cx
                    val ey = py - cy
                    ex * ex + ey * ey
                }
                if (dist > max) {
                    max = dist
                    idx = i
                }
            }
            if (max > limit) {
                keep[idx] = true
                mark(a, idx)
                mark(idx, b)
            }
        }
        mark(0, src.lastIndex)
        return src.filterIndexed { i, _ -> keep[i] }
    }

    private fun decimate(src: List<Pair<Int, Int>>, max: Int): List<Pair<Int, Int>> {
        if (src.size <= max) return src
        val out = ArrayList<Pair<Int, Int>>(max)
        val step = (src.size - 1).toDouble() / (max - 1)
        for (i in 0 until max) {
            val p = src[(i * step).roundToInt().coerceIn(0, src.lastIndex)]
            if (out.lastOrNull() != p) out.add(p)
        }
        return out
    }

    private fun quantize(src: List<Pair<Double, Double>>): List<Pair<Int, Int>> {
        val out = ArrayList<Pair<Int, Int>>(src.size)
        for ((e, n) in src) {
            val ee = e.roundToInt()
            val nn = n.roundToInt()
            if (ee !in -30000..30000 || nn !in -30000..30000) continue
            val p = ee to nn
            if (out.lastOrNull() != p) out.add(p)
        }
        return out
    }

    private fun utf8Cut(text: String, maxBytes: Int): ByteArray {
        val raw = text.toByteArray(Charsets.UTF_8)
        var end = minOf(raw.size, maxBytes)
        while (end > 0 && (raw[end - 1].toInt() and 0xC0) == 0x80) end--
        if (end == 0) return ByteArray(0)
        val lead = raw[end - 1].toInt() and 0xFF
        val seq = when {
            lead and 0x80 == 0 -> 1
            lead and 0xE0 == 0xC0 -> 2
            lead and 0xF0 == 0xE0 -> 3
            lead and 0xF8 == 0xF0 -> 4
            else -> 1
        }
        if (end - 1 + seq > maxBytes) end -= 1
        return if (end <= 0) ByteArray(0) else raw.copyOf(end)
    }

    private fun clsOf(highway: String) = when (highway) {
        "motorway", "motorway_link", "trunk", "trunk_link", "primary", "primary_link" -> CLS_MAJOR
        "secondary", "secondary_link", "tertiary", "tertiary_link",
        "unclassified", "residential", "living_street", "road" -> CLS_STREET
        else -> CLS_MINOR
    }

    private fun putI16(buf: java.io.ByteArrayOutputStream, v: Int) {
        buf.write(v and 0xff)
        buf.write(v ushr 8 and 0xff)
    }

    private fun post(endpoint: String, query: String): String {
        val conn = (URL(endpoint).openConnection() as HttpURLConnection).apply {
            requestMethod = "POST"
            connectTimeout = 5000
            readTimeout = 14000
            doOutput = true
            setRequestProperty("Content-Type", "application/x-www-form-urlencoded; charset=UTF-8")
            setRequestProperty("User-Agent", "BikeHud/1.2 bicycle-nav")
            setRequestProperty("Accept", "application/json")
        }
        try {
            val body = "data=" + URLEncoder.encode(query, "UTF-8")
            conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
            val code = conn.responseCode
            val stream = if (code in 200..299) conn.inputStream else conn.errorStream
            val text = stream.bufferedReader().use { it.readText() }
            if (code !in 200..299 || !text.trimStart().startsWith("{")) {
                throw IllegalStateException("路网服务暂时不可用")
            }
            if (text.length > 3_000_000) throw IllegalStateException("这一带路网太大")
            return text
        } finally {
            conn.disconnect()
        }
    }

    private const val CLS_MINOR = 0
    private const val CLS_STREET = 1
    private const val CLS_MAJOR = 2
    private const val CLS_ROUTE = 3
    private const val CLS_BUILDING = 10
    private const val CLS_PARK = 11
    private const val CLS_WATER = 12
    private const val CLS_BLOCK = 13
    private const val CLS_STREAM = 15
    private const val CLS_LABEL = 20
    // 21 红绿灯 22 摄像头 23 测速/限速 24 地铁 25 超市 —— 与固件 CLS_ICON_* 一致

    private val HIGHWAYS = setOf(
        "motorway", "motorway_link", "trunk", "trunk_link",
        "primary", "primary_link", "secondary", "secondary_link",
        "tertiary", "tertiary_link", "unclassified", "residential",
        "living_street", "service", "cycleway", "path", "footway",
        "pedestrian", "track", "road"
    )

    private val GREEN = setOf("park", "garden", "pitch", "playground", "grass", "forest", "meadow", "recreation_ground")

    private val ENDPOINTS = listOf(
        "https://overpass.kumi.systems/api/interpreter",
        "https://overpass-api.de/api/interpreter",
        "https://overpass.openstreetmap.fr/api/interpreter",
        "https://overpass.nchc.org.tw/api/interpreter"
    )
}
