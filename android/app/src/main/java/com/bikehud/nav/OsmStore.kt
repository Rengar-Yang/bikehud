package com.bikehud.nav

import android.content.Context
import android.os.SystemClock
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.util.Locale
import java.util.PriorityQueue
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.Semaphore
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock
import java.util.zip.GZIPInputStream
import java.util.zip.GZIPOutputStream
import kotlin.math.abs
import kotlin.math.floor
import kotlin.math.roundToInt

/** 坐标一律存 GCJ-02 的 1e7 整数，x/y 交错。 */
class Way(val id: Long, val cls: Int, val speed: Int, val name: String, val xy: IntArray) {
    val size get() = xy.size / 2
}

class Spot(val type: Int, val value: Int, val x: Int, val y: Int, val name: String)

class Tile(val key: Long, val ways: List<Way>, val spots: List<Spot>, val at: Long)

/**
 * z14 墨卡托瓦片缓存（每块约 2 公里见方）：内存 + 磁盘 30 天。
 * 底图优先取 OpenFreeMap 的 CDN 矢量瓦片（国内可直连，单块约 1 秒），
 * 失败再退回 Overpass；高德兴趣点（含红绿灯、电子眼）按同一瓦片缓存。
 */
object OsmStore {
    const val Z = 14
    private const val MAGIC = 0x42484433
    private const val TTL_MS = 30L * 24 * 3600 * 1000
    private const val MEM_TILES = 96

    private lateinit var dir: File
    private val mem = object : LinkedHashMap<Long, Tile>(64, 0.75f, true) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<Long, Tile>?) = size > MEM_TILES
    }
    private val amapMem = object : LinkedHashMap<Long, List<Spot>>(64, 0.75f, true) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<Long, List<Spot>>?) = size > MEM_TILES
    }
    private val retryAt = ConcurrentHashMap<Long, Long>()
    private val fails = ConcurrentHashMap<Long, Int>()
    private val amapRetryAt = ConcurrentHashMap<Long, Long>()
    /** 部分类别没取到的高德瓦片：已成功的类别下标和已取到的点，补齐前只放内存。 */
    private val amapPartial = ConcurrentHashMap<Long, Pair<Set<Int>, List<Spot>>>()
    @Volatile private var amapBlockedUntil = 0L
    /** 矢量瓦片连续失败的次数；多次失败说明网络或服务在限流，整条路线的预下载先停一会儿。 */
    @Volatile private var vecFails = 0
    @Volatile private var vecPauseUntil = 0L
    private val tileLane = Lane(4) { fetchTile(it) }
    /** 整条路线的预下载单独一条慢车道：一块一块下，中间歇一下，免得把瓦片服务打到限流。 */
    private val routeLane = Lane(1) {
        if (SystemClock.elapsedRealtime() < vecPauseUntil) {
            retryAt[it] = vecPauseUntil
        } else {
            fetchTile(it)
            Thread.sleep(1500)
        }
    }
    private val amapLane = Lane(1) { fetchAmap(it, amapKeyNow) }
    @Volatile private var amapKeyNow = ""
    private val http = Executors.newCachedThreadPool()
    /** Overpass 很慢，同时最多跑两个，免得占满下载线程。 */
    private val overpassGate = Semaphore(2)
    @Volatile private var preferred = 0
    val version = AtomicInteger(0)
    @Volatile var lastError = ""
        private set

    fun init(context: Context) {
        if (::dir.isInitialized) return
        dir = File(context.cacheDir, "osm/v4").apply { mkdirs() }
        File(context.cacheDir, "osm/v2").deleteRecursively()
        File(context.cacheDir, "osm/v3").deleteRecursively()
        val old = Regex("^-?\\d+_-?\\d+\\.bin$")
        Thread {
            dir.listFiles()?.forEach { if (old.matches(it.name)) it.delete() }
        }.apply { isDaemon = true }.start()
    }

    fun key(ix: Int, iy: Int): Long = (ix.toLong() shl 32) or (iy.toLong() and 0xffffffffL)
    private fun ixOf(key: Long) = (key shr 32).toInt()
    private fun iyOf(key: Long) = key.toInt()

    private fun tileX(lng: Double) = (lng + 180.0) / 360.0 * (1 shl Z)

    private fun tileY(lat: Double): Double {
        val r = Math.toRadians(lat.coerceIn(-85.0, 85.0))
        return (1 - kotlin.math.ln(kotlin.math.tan(r) + 1 / kotlin.math.cos(r)) / Math.PI) / 2 * (1 shl Z)
    }

    private fun lngOf(x: Int) = x.toDouble() / (1 shl Z) * 360.0 - 180.0

    private fun latOf(y: Int) = Math.toDegrees(kotlin.math.atan(kotlin.math.sinh(Math.PI * (1 - 2.0 * y / (1 shl Z)))))

    /** 覆盖一个 GCJ 正方形的瓦片，按离中心由近到远排好。 */
    fun keysFor(center: LatLng, halfM: Double): List<Long> {
        val w = Geo.gcjToWgs(center.lng, center.lat)
        val dLat = halfM / 110540.0
        val dLng = halfM / (111320.0 * kotlin.math.cos(Math.toRadians(w.lat)))
        val x0 = floor(tileX(w.lng - dLng)).toInt()
        val x1 = floor(tileX(w.lng + dLng)).toInt()
        val y0 = floor(tileY(w.lat + dLat)).toInt()
        val y1 = floor(tileY(w.lat - dLat)).toInt()
        val cx = tileX(w.lng) - 0.5
        val cy = tileY(w.lat) - 0.5
        val out = ArrayList<Long>()
        for (x in x0..x1) for (y in y0..y1) out.add(key(x, y))
        out.sortBy { val dx = ixOf(it) - cx; val dy = iyOf(it) - cy; dx * dx + dy * dy }
        return out
    }

    fun makeWay(id: Long, cls: Int, speed: Int, name: String, pts: List<Pair<Double, Double>>): Way {
        val simple = simplifyDeg(pts, if (cls == CLS_BUILDING) 1.0 else 1.5)
        val xy = IntArray(simple.size * 2)
        for ((i, p) in simple.withIndex()) {
            xy[i * 2] = Geo.e7(p.first)
            xy[i * 2 + 1] = Geo.e7(p.second)
        }
        return Way(id, cls, speed, name, xy)
    }

    fun tile(key: Long): Tile? {
        synchronized(mem) { mem[key]?.let { return it } }
        val file = File(dir, "$TILE_FILE${ixOf(key)}_${iyOf(key)}.bin")
        if (!file.exists()) return null
        if (System.currentTimeMillis() - file.lastModified() > TTL_MS) return null
        val t = try {
            readTile(key, file)
        } catch (_: Exception) {
            file.delete()
            null
        } ?: return null
        synchronized(mem) { mem[key] = t }
        return t
    }

    fun amap(key: Long): List<Spot>? {
        synchronized(amapMem) { amapMem[key]?.let { return it } }
        val file = File(dir, "a2_${ixOf(key)}_${iyOf(key)}.bin")
        if (!file.exists() || System.currentTimeMillis() - file.lastModified() > TTL_MS) return null
        val spots = try {
            DataInputStream(BufferedInputStream(GZIPInputStream(FileInputStream(file)))).use { readSpots(it) }
        } catch (_: Exception) {
            file.delete()
            null
        } ?: return null
        synchronized(amapMem) { amapMem[key] = spots }
        return spots
    }

    fun has(key: Long) = tile(key) != null

    fun pending(): Int = tileLane.busy() + routeLane.busy() + amapLane.busy()

    /** 这块瓦片（路网或高德点）还在排队或下载中。 */
    fun loading(key: Long) = tileLane.has(key) || amapLane.has(key)

    /**
     * 缺的瓦片排进下载队列，下好后 version 自增。
     * tier 越大越先下：TIER_VIEW 是码表当前画面，TIER_AHEAD 是前方几公里，TIER_ROUTE 是整条路线（只下路网）。
     * 同一层里按 keys 的顺序下，所以调用方要把近的放前面。
     */
    fun ensure(keys: List<Long>, amapKey: String, tier: Int = TIER_VIEW) {
        val now = SystemClock.elapsedRealtime()
        val withAmap = amapKey.isNotBlank() && tier > TIER_ROUTE && now >= amapBlockedUntil
        if (withAmap) amapKeyNow = amapKey
        for ((i, k) in keys.withIndex()) {
            if ((retryAt[k] ?: 0L) <= now && !tileLane.has(k) && tile(k) == null) {
                if (tier == TIER_ROUTE) routeLane.offer(k, tier, i) else tileLane.offer(k, tier, i)
            }
            if (withAmap && (amapRetryAt[k] ?: 0L) <= now && (amap(k) == null || amapPartial.containsKey(k))) {
                amapLane.offer(k, tier, i)
            }
        }
    }

    @Volatile var amapError = ""

    /** 内存里已有的高德点：(瓦片数, 红绿灯, 摄像头, 其他)。 */
    fun amapStats(): IntArray {
        val r = IntArray(4)
        synchronized(amapMem) {
            for (list in amapMem.values) {
                r[0]++
                for (s in list) when (s.type) {
                    Poi.LIGHT -> r[1]++
                    Poi.CAMERA -> r[2]++
                    else -> r[3]++
                }
            }
        }
        return r
    }

    fun cacheInfo(): Pair<Int, Long> {
        val files = dir.listFiles() ?: return 0 to 0L
        return files.size to files.sumOf { it.length() }
    }

    fun clear() {
        synchronized(mem) { mem.clear() }
        synchronized(amapMem) { amapMem.clear() }
        dir.listFiles()?.forEach { it.delete() }
        retryAt.clear()
        fails.clear()
        amapRetryAt.clear()
        amapPartial.clear()
        amapBlockedUntil = 0L
        version.incrementAndGet()
    }

    private fun fetchTile(key: Long) {
        if (tile(key) != null) return
        var vecErr = ""
        try {
            val tile = try {
                vectorTile(key).also {
                    vecFails = 0
                }
            } catch (e: Exception) {
                vecErr = "矢量瓦片${netText(e)}"
                if (++vecFails >= 3) vecPauseUntil = SystemClock.elapsedRealtime() + 60_000L
                if (!overpassGate.tryAcquire()) throw IllegalStateException(vecErr)
                try {
                    val s = latOf(iyOf(key) + 1)
                    val n = latOf(iyOf(key))
                    val w = lngOf(ixOf(key))
                    val east = lngOf(ixOf(key) + 1)
                    val bbox = String.format(Locale.US, "%.5f,%.5f,%.5f,%.5f", s, w, n, east)
                    parse(key, overpass(query(bbox)))
                } catch (o: Exception) {
                    throw IllegalStateException("$vecErr；备用源${netText(o)}")
                } finally {
                    overpassGate.release()
                }
            }
            writeTile(tile)
            synchronized(mem) { mem[key] = tile }
            retryAt.remove(key)
            fails.remove(key)
            lastError = ""
            version.incrementAndGet()
        } catch (e: Exception) {
            lastError = e.message ?: "路网下载失败"
            val n = (fails[key] ?: 0) + 1
            fails[key] = n
            retryAt[key] = SystemClock.elapsedRealtime() + minOf(30000L, 4000L shl (n - 1).coerceAtMost(3))
        }
    }

    /** 把常见的网络异常说成人话。 */
    private fun netText(e: Exception): String = when (e) {
        is java.net.UnknownHostException -> "：域名解析失败，检查网络"
        is java.net.SocketTimeoutException -> "：连接超时"
        is java.net.ConnectException -> "：连不上服务器"
        is javax.net.ssl.SSLException -> "：加密连接被中断"
        else -> "：" + (e.message ?: e.javaClass.simpleName)
    }

    @Volatile private var tileTemplate: String? = null

    /** 瓦片地址模板；上次拿到的存在磁盘上，开机不用先访问索引。 */
    private fun template(): String {
        tileTemplate?.let { return it }
        val saved = File(dir, "template.txt")
        if (saved.exists() && System.currentTimeMillis() - saved.lastModified() < 3L * 24 * 3600 * 1000) {
            val url = saved.readText().trim()
            if (url.contains("{z}")) {
                tileTemplate = url
                return url
            }
        }
        val text = String(httpGet(TILEJSON, 15000), Charsets.UTF_8)
        val url = JSONObject(text).getJSONArray("tiles").getString(0)
        tileTemplate = url
        runCatching { saved.writeText(url) }
        return url
    }

    private fun vectorTile(key: Long): Tile {
        var lastErr: Exception? = null
        repeat(2) { attempt ->
            try {
                val url = template().replace("{z}", Z.toString())
                    .replace("{x}", ixOf(key).toString()).replace("{y}", iyOf(key).toString())
                var bytes = httpGet(url, 20000)
                if (bytes.size >= 2 && bytes[0] == 0x1f.toByte() && bytes[1] == 0x8b.toByte()) {
                    bytes = GZIPInputStream(bytes.inputStream()).use { it.readBytes() }
                }
                return Mvt.decode(key, ixOf(key), iyOf(key), Z, bytes)
            } catch (e: NoTile) {
                return Tile(key, emptyList(), emptyList(), System.currentTimeMillis())
            } catch (e: Exception) {
                lastErr = e
                if (attempt == 0) {
                    tileTemplate = null
                    /* 旧版本的瓦片会被服务端删掉，返回 4xx 时换新地址 */
                    if (e.message?.contains("HTTP 4") == true) File(dir, "template.txt").delete()
                }
            }
        }
        throw lastErr ?: IllegalStateException("矢量瓦片下载失败")
    }

    private class NoTile : Exception()

    private fun httpGet(url: String, timeout: Int): ByteArray {
        val conn = (URL(url).openConnection() as HttpURLConnection).apply {
            connectTimeout = 10000
            readTimeout = timeout
            setRequestProperty("User-Agent", "BikeHud/2.1 bicycle-nav")
        }
        try {
            val code = conn.responseCode
            if (code == 204) throw NoTile()
            if (code !in 200..299) throw IllegalStateException("瓦片 HTTP $code")
            return conn.inputStream.use { it.readBytes() }
        } finally {
            conn.disconnect()
        }
    }

    /** 每条语句单独带 bbox，输出的是完整几何，跨瓦片的路按 id 去重。 */
    private fun query(bbox: String): String {
        val parts = listOf(
            "way[highway]",
            "way[building]",
            "way[natural~\"^(water|wood|scrub|wetland|grassland)$\"]",
            "way[waterway~\"^(river|stream|canal|riverbank|ditch|drain)$\"]",
            "way[leisure~\"^(park|garden|pitch|playground|nature_reserve|golf_course)$\"]",
            "way[landuse~\"^(grass|forest|meadow|recreation_ground|residential|commercial|retail|village_green|cemetery|reservoir|basin)$\"]",
            "way[railway~\"^(rail|subway|light_rail|tram)$\"]",
            "node[highway~\"^(traffic_signals|speed_camera|bus_stop)$\"]",
            "node[railway=station]",
            "node[amenity~\"^(toilets|fuel|hospital|bicycle_rental|drinking_water|school|university|parking|restaurant|fast_food|cafe)$\"]",
            "node[shop~\"^(supermarket|convenience|mall|department_store)$\"]",
            "node[tourism~\"^(attraction|viewpoint|museum)$\"]",
            "node[place~\"^(suburb|neighbourhood|quarter|village)$\"]"
        )
        return "[out:json][timeout:25];(" + parts.joinToString("") { "$it($bbox);" } + ");out geom qt;"
    }

    private fun overpass(query: String): String {
        val n = ENDPOINTS.size
        val start = preferred
        val results = LinkedBlockingQueue<Pair<Int, Result<String>>>()
        val conns = ConcurrentHashMap<Int, HttpURLConnection>()
        var launched = 0
        var failed = 0
        var lastFail: Throwable? = null
        fun launch() {
            val idx = (start + launched) % n
            launched++
            http.execute {
                results.put(idx to runCatching { post(ENDPOINTS[idx], query) { conns[idx] = it } })
            }
        }
        launch()
        val deadline = SystemClock.elapsedRealtime() + 45000L
        try {
            while (true) {
                val left = deadline - SystemClock.elapsedRealtime()
                if (left <= 0) throw IllegalStateException("路网服务超时")
                val wait = if (launched < minOf(3, n)) minOf(left, 5000L) else left
                val r = results.poll(wait, TimeUnit.MILLISECONDS)
                if (r == null) {
                    if (launched < minOf(3, n)) launch()
                    continue
                }
                val (idx, res) = r
                if (res.isSuccess) {
                    preferred = idx
                    return res.getOrThrow()
                }
                lastFail = res.exceptionOrNull()
                failed++
                if (failed >= launched) {
                    if (launched < n) launch() else throw IllegalStateException(lastFail?.message ?: "路网服务暂时不可用")
                }
            }
        } finally {
            conns.values.forEach { runCatching { it.disconnect() } }
        }
    }

    private fun post(endpoint: String, query: String, track: (HttpURLConnection) -> Unit): String {
        val conn = (URL(endpoint).openConnection() as HttpURLConnection).apply {
            requestMethod = "POST"
            connectTimeout = 6000
            readTimeout = 40000
            doOutput = true
            setRequestProperty("Content-Type", "application/x-www-form-urlencoded; charset=UTF-8")
            setRequestProperty("User-Agent", "BikeHud/2.0 bicycle-nav")
        }
        track(conn)
        try {
            val body = "data=" + URLEncoder.encode(query, "UTF-8")
            conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
            val code = conn.responseCode
            if (code !in 200..299) throw IllegalStateException("路网服务 HTTP $code")
            val text = conn.inputStream.bufferedReader().use { it.readText() }
            if (!text.trimStart().startsWith("{")) throw IllegalStateException("路网服务返回异常")
            val remark = text.substringAfter("\"remark\"", "").take(200)
            if (remark.contains("runtime error", true)) throw IllegalStateException("路网服务忙")
            return text
        } finally {
            conn.disconnect()
        }
    }

    private fun parse(key: Long, text: String): Tile {
        val root = JSONObject(text)
        val elements = root.optJSONArray("elements") ?: throw IllegalStateException("路网数据为空")
        val ways = ArrayList<Way>()
        val spots = ArrayList<Spot>()
        for (i in 0 until elements.length()) {
            val el = elements.optJSONObject(i) ?: continue
            val tags = el.optJSONObject("tags") ?: continue
            when (el.optString("type")) {
                "node" -> node(el, tags)?.let { spots.add(it) }
                "way" -> way(el, tags, ways, spots)
            }
        }
        return Tile(key, ways, spots, System.currentTimeMillis())
    }

    private fun node(el: JSONObject, tags: JSONObject): Spot? {
        val lat = el.optDouble("lat", Double.NaN)
        val lon = el.optDouble("lon", Double.NaN)
        if (lat.isNaN() || lon.isNaN()) return null
        val name = cleanName(tags.optString("name:zh").ifBlank { tags.optString("name") })
        val type = when {
            tags.optString("highway") == "traffic_signals" -> Poi.LIGHT
            tags.optString("highway") == "speed_camera" -> Poi.CAMERA
            tags.optString("highway") == "bus_stop" -> Poi.BUS
            tags.optString("railway") == "station" ->
                if (tags.optString("station") == "subway" || tags.optString("subway") == "yes" ||
                    tags.optString("station") == "light_rail") Poi.SUBWAY else return null
            else -> when (tags.optString("amenity")) {
                "toilets" -> Poi.TOILET
                "fuel" -> Poi.FUEL
                "hospital" -> Poi.HOSPITAL
                "bicycle_rental" -> Poi.BIKE
                "drinking_water" -> Poi.WATER
                "school", "university" -> Poi.SCHOOL
                "parking" -> Poi.PARKING
                "restaurant", "fast_food", "cafe" -> Poi.FOOD
                else -> when (tags.optString("shop")) {
                    "supermarket", "mall", "department_store" -> Poi.MARKET
                    "convenience" -> Poi.STORE
                    else -> when {
                        tags.optString("tourism").isNotBlank() -> Poi.SIGHT
                        tags.optString("place").isNotBlank() -> if (name.length >= 2) Poi.LABEL else return null
                        else -> return null
                    }
                }
            }
        }
        val value = if (type == Poi.CAMERA) speedOf(tags.optString("maxspeed")) else 0
        val g = Geo.wgsToGcj(lon, lat)
        val shown = if (type == Poi.SUBWAY && name.isNotEmpty() && !name.endsWith("站")) name + "站" else name
        return Spot(type, value, Geo.e7(g.lng), Geo.e7(g.lat), shown)
    }

    private fun way(el: JSONObject, tags: JSONObject, ways: MutableList<Way>, spots: MutableList<Spot>) {
        val cls = classOf(tags) ?: return
        val geom = el.optJSONArray("geometry") ?: return
        val runs = ArrayList<ArrayList<Pair<Double, Double>>>()
        var pts = ArrayList<Pair<Double, Double>>(geom.length())
        for (k in 0 until geom.length()) {
            val p = geom.optJSONObject(k)
            val lat = p?.optDouble("lat", Double.NaN) ?: Double.NaN
            val lon = p?.optDouble("lon", Double.NaN) ?: Double.NaN
            if (lat.isNaN() || lon.isNaN()) {
                if (pts.size >= 2) runs.add(pts)
                pts = ArrayList()
                continue
            }
            val g = Geo.wgsToGcj(lon, lat)
            pts.add(g.lng to g.lat)
        }
        if (pts.size >= 2) runs.add(pts)
        if (runs.isEmpty()) return
        val speed = when {
            cls <= CLS_HIGHWAY && cls != CLS_RAIL -> speedOf(tags.optString("maxspeed"))
            cls == CLS_BUILDING -> heightOf(tags)
            else -> 0
        }
        val name = cleanName(tags.optString("name:zh").ifBlank { tags.optString("name") })
        val roadName = if (cls == CLS_MAJOR || cls == CLS_STREET || cls == CLS_HIGHWAY) name else ""
        val osmId = el.optLong("id")
        var simple: List<Pair<Double, Double>> = emptyList()
        for ((r, run) in runs.withIndex()) {
            simple = simplifyDeg(run, if (cls == CLS_BUILDING) 1.0 else 1.5)
            val xy = IntArray(simple.size * 2)
            for ((i, p) in simple.withIndex()) {
                xy[i * 2] = Geo.e7(p.first)
                xy[i * 2 + 1] = Geo.e7(p.second)
            }
            ways.add(Way(osmId * 16 + r.coerceAtMost(15), cls, speed, roadName, xy))
        }
        if ((cls == CLS_PARK || cls == CLS_WATER) && name.length >= 2 && simple.size >= 4) {
            var sx = 0.0
            var sy = 0.0
            for (p in simple) {
                sx += p.first
                sy += p.second
            }
            spots.add(Spot(Poi.LABEL, 0, Geo.e7(sx / simple.size), Geo.e7(sy / simple.size), name))
        }
    }

    internal fun undergroundBuilding(tag: (String) -> String): Boolean {
        fun negative(key: String) = (tag(key).toDoubleOrNull() ?: 0.0) < 0
        return tag("location") == "underground" || tag("brunnel") == "tunnel" ||
            tag("tunnel") in setOf("yes", "true", "1") || tag("station") == "subway" ||
            tag("railway") == "subway" || tag("building") in setOf("subway", "underground") ||
            tag("class") == "subway" || tag("subclass") == "subway" ||
            negative("layer") || negative("level") || negative("render_height") || negative("height")
    }

    private fun classOf(tags: JSONObject): Int? {
        if (tags.has("building") && undergroundBuilding { tags.optString(it) }) return null
        val highway = tags.optString("highway")
        if (highway.isNotBlank()) {
            val service = tags.optString("service")
            return when (highway) {
                "motorway", "motorway_link", "trunk", "trunk_link" -> CLS_HIGHWAY
                "primary", "primary_link", "secondary", "secondary_link" -> CLS_MAJOR
                "tertiary", "tertiary_link", "unclassified", "residential", "living_street", "road" -> CLS_STREET
                "service" -> if (service == "parking_aisle" || service == "driveway") null else CLS_MINOR
                "cycleway" -> CLS_CYCLE
                "path" -> if (tags.optString("bicycle") == "designated") CLS_CYCLE else CLS_PATH
                "footway", "pedestrian", "track", "bridleway" -> CLS_PATH
                else -> null
            }
        }
        val railway = tags.optString("railway")
        if (railway.isNotBlank()) {
            if (tags.optString("tunnel").let { it.isNotBlank() && it != "no" }) return null
            if ((tags.optString("layer").toIntOrNull() ?: 0) < 0) return null
            return CLS_RAIL
        }
        val building = tags.optString("building")
        if (building.isNotBlank() && building != "no") return CLS_BUILDING
        val natural = tags.optString("natural")
        val waterway = tags.optString("waterway")
        val landuse = tags.optString("landuse")
        if (natural == "water" || waterway == "riverbank" || landuse == "reservoir" || landuse == "basin") return CLS_WATER
        if (waterway.isNotBlank()) return CLS_STREAM
        val leisure = tags.optString("leisure")
        if (natural == "wood" || landuse == "forest" || landuse == "orchard") return CLS_WOOD
        if (leisure == "park" || leisure == "garden" || leisure == "nature_reserve") return CLS_PARK
        if (leisure.isNotBlank() || natural.isNotBlank()) return CLS_GRASS
        return when (landuse) {
            "residential", "commercial", "retail" -> CLS_BLOCK
            "" -> null
            else -> CLS_GRASS
        }
    }

    private fun speedOf(raw: String): Int {
        val t = raw.trim().lowercase(Locale.US)
        val num = t.takeWhile { it.isDigit() }.toIntOrNull() ?: return 0
        val kmh = if (t.contains("mph")) (num * 1.609).toInt() else num
        return if (kmh in 5..150) kmh else 0
    }

    /** 建筑高度（米），0 表示未知 */
    private fun heightOf(tags: JSONObject): Int {
        val h = tags.optString("height").trim().takeWhile { it.isDigit() || it == '.' }.toDoubleOrNull()
        if (h != null && h > 0) return h.roundToInt().coerceIn(1, 255)
        val lv = tags.optString("building:levels").trim().takeWhile { it.isDigit() }.toIntOrNull() ?: return 0
        return (lv * 3.2).roundToInt().coerceIn(0, 255)
    }

    fun cleanName(raw: String): String {
        var s = raw.trim()
        val cut = s.indexOfFirst { it == '(' || it == '（' }
        if (cut > 0) s = s.substring(0, cut)
        if (s.contains("地铁站")) s = s.substringBefore("地铁站") + "站"
        return s.trim()
    }

    private fun simplifyDeg(src: List<Pair<Double, Double>>, epsM: Double): List<Pair<Double, Double>> {
        if (src.size < 3) return src
        val lat0 = src[0].second
        val kx = 111320.0 * kotlin.math.cos(Math.toRadians(lat0))
        val ky = 110540.0
        val keep = BooleanArray(src.size)
        keep[0] = true
        keep[src.lastIndex] = true
        val limit = epsM * epsM
        val stack = ArrayDeque<Pair<Int, Int>>()
        stack.addLast(0 to src.lastIndex)
        while (stack.isNotEmpty()) {
            val (a, b) = stack.removeLast()
            if (b <= a + 1) continue
            val ax = src[a].first * kx
            val ay = src[a].second * ky
            val dx = src[b].first * kx - ax
            val dy = src[b].second * ky - ay
            val len2 = dx * dx + dy * dy
            var max = 0.0
            var idx = a
            for (i in a + 1 until b) {
                val px = src[i].first * kx - ax
                val py = src[i].second * ky - ay
                val d = if (len2 < 1e-6) {
                    px * px + py * py
                } else {
                    val t = ((px * dx + py * dy) / len2).coerceIn(0.0, 1.0)
                    val ex = px - dx * t
                    val ey = py - dy * t
                    ex * ex + ey * ey
                }
                if (d > max) {
                    max = d
                    idx = i
                }
            }
            if (max > limit) {
                keep[idx] = true
                stack.addLast(a to idx)
                stack.addLast(idx to b)
            }
        }
        return src.filterIndexed { i, _ -> keep[i] }
    }

    private fun writeTile(tile: Tile) {
        val file = File(dir, "$TILE_FILE${ixOf(tile.key)}_${iyOf(tile.key)}.bin")
        val tmp = File(dir, file.name + ".tmp")
        DataOutputStream(BufferedOutputStream(GZIPOutputStream(FileOutputStream(tmp)))).use { out ->
            out.writeInt(MAGIC)
            out.writeInt(tile.ways.size)
            for (w in tile.ways) {
                out.writeLong(w.id)
                out.writeByte(w.cls)
                out.writeByte(w.speed)
                out.writeUTF(w.name)
                out.writeShort(w.size)
                var px = 0
                var py = 0
                for (i in 0 until w.size) {
                    out.writeInt(w.xy[i * 2] - px)
                    out.writeInt(w.xy[i * 2 + 1] - py)
                    px = w.xy[i * 2]
                    py = w.xy[i * 2 + 1]
                }
            }
            writeSpots(out, tile.spots)
        }
        tmp.renameTo(file)
    }

    private fun readTile(key: Long, file: File): Tile {
        DataInputStream(BufferedInputStream(GZIPInputStream(FileInputStream(file)))).use { inp ->
            if (inp.readInt() != MAGIC) throw IllegalStateException("bad tile")
            val nw = inp.readInt()
            val ways = ArrayList<Way>(nw)
            repeat(nw) {
                val id = inp.readLong()
                val cls = inp.readUnsignedByte()
                val speed = inp.readUnsignedByte()
                val name = inp.readUTF()
                val n = inp.readUnsignedShort()
                val xy = IntArray(n * 2)
                var px = 0
                var py = 0
                for (i in 0 until n) {
                    px += inp.readInt()
                    py += inp.readInt()
                    xy[i * 2] = px
                    xy[i * 2 + 1] = py
                }
                ways.add(Way(id, cls, speed, name, xy))
            }
            return Tile(key, ways, readSpots(inp), file.lastModified())
        }
    }

    private fun writeSpots(out: DataOutputStream, spots: List<Spot>) {
        out.writeInt(spots.size)
        for (s in spots) {
            out.writeByte(s.type)
            out.writeByte(s.value)
            out.writeInt(s.x)
            out.writeInt(s.y)
            out.writeUTF(s.name)
        }
    }

    private fun readSpots(inp: DataInputStream): List<Spot> {
        val n = inp.readInt()
        val out = ArrayList<Spot>(n)
        repeat(n) {
            val type = inp.readUnsignedByte()
            val value = inp.readUnsignedByte()
            val x = inp.readInt()
            val y = inp.readInt()
            out.add(Spot(type, value, x, y, inp.readUTF()))
        }
        return out
    }

    private fun fetchAmap(key: Long, amapKey: String) {
        if (amapKey.isBlank() || SystemClock.elapsedRealtime() < amapBlockedUntil) return
        val prev = amapPartial[key]
        if (prev == null && amap(key) != null) return
        val a = Geo.wgsToGcj(lngOf(ixOf(key)), latOf(iyOf(key) + 1))
        val b = Geo.wgsToGcj(lngOf(ixOf(key) + 1), latOf(iyOf(key)))
        val done = HashSet(prev?.first.orEmpty())
        val out = ArrayList(prev?.second.orEmpty())
        var err: Exception? = null
        for ((i, group) in AMAP_GROUPS.withIndex()) {
            if (i in done) continue
            try {
                out.addAll(Amap.polygonPois(amapKey, a, b, group.first, group.second))
                done.add(i)
            } catch (e: Amap.QuotaError) {
                err = e
                amapBlockedUntil = SystemClock.elapsedRealtime() + 30 * 60_000L
                break
            } catch (e: Exception) {
                err = e
            }
        }
        val spots = dedupe(out)
        if (done.size == AMAP_GROUPS.size) {
            val file = File(dir, "a2_${ixOf(key)}_${iyOf(key)}.bin")
            DataOutputStream(BufferedOutputStream(GZIPOutputStream(FileOutputStream(file)))).use { writeSpots(it, spots) }
            amapPartial.remove(key)
            amapRetryAt.remove(key)
            amapError = ""
        } else {
            amapError = err?.message ?: "高德兴趣点失败"
            if (done.isNotEmpty()) amapPartial[key] = done to spots
            amapRetryAt[key] = SystemClock.elapsedRealtime() + if (done.isEmpty()) 30000L else 15000L
        }
        if (done.isNotEmpty()) {
            synchronized(amapMem) { amapMem[key] = spots }
            version.incrementAndGet()
        }
    }

    /** 地铁出入口、分店之类同名点只留一个。 */
    private fun dedupe(src: List<Spot>): List<Spot> {
        val out = ArrayList<Spot>()
        for (s in src) {
            val point = s.type == Poi.LIGHT || s.type == Poi.CAMERA
            val gx = if (point) 2000 else 45000
            val gy = if (point) 1800 else 40000
            val dupe = out.any {
                it.type == s.type && (point || it.name == s.name) &&
                    abs(it.x - s.x) < gx && abs(it.y - s.y) < gy
            }
            if (!dupe) out.add(s)
        }
        return out
    }

    /** 高德覆盖的类型，OSM 的同类点只在高德附近没有时才用。 */
    val AMAP_TYPES = setOf(Poi.SUBWAY, Poi.MARKET, Poi.STORE, Poi.TOILET, Poi.FUEL, Poi.HOSPITAL, Poi.SIGHT, Poi.SCHOOL, Poi.BUS)

    /** 每次查询最多 25 条一页；类别合在一起时高德按热度排，超市会被景点、学校挤掉，所以分开查。 */
    private val AMAP_GROUPS = listOf(
        "060400|060100" to 3,
        "060200" to 2,
        "150500" to 1,
        "090100|200300|010100" to 2,
        "110000|141200" to 2,
        "150700" to 2
    )

    private const val TILEJSON = "https://tiles.openfreemap.org/planet"

    const val TIER_ROUTE = 0
    const val TIER_AHEAD = 1
    const val TIER_VIEW = 2

    const val CLS_MINOR = 0
    const val CLS_STREET = 1
    const val CLS_MAJOR = 2
    const val CLS_ROUTE = 3
    const val CLS_CYCLE = 4
    const val CLS_RAIL = 5
    const val CLS_PATH = 6
    const val CLS_HIGHWAY = 7
    const val CLS_BUILDING = 10
    const val CLS_PARK = 11
    const val CLS_WATER = 12
    const val CLS_BLOCK = 13
    const val CLS_STREAM = 15
    /** 树林（成片种树）和草地、球场之类（不种树）；公园 CLS_PARK 稀疏种树 */
    const val CLS_WOOD = 16
    /** 分类变了就换前缀，旧缓存自然作废 */
    private const val TILE_FILE = "t4_"
    const val CLS_GRASS = 17
    /** 路线上的上坡、下坡，画在普通路线颜色上面。编号要小于 CLS_LABEL。 */
    const val CLS_CLIMB = 18
    const val CLS_DESCEND = 19
    /** 只带路名的线，不画，只用来放路名。 */
    const val CLS_NAMELINE = 30
    const val CLS_LABEL = 20
    const val CLS_POI = 21

    private val ENDPOINTS = listOf(
        "https://overpass.kumi.systems/api/interpreter",
        "https://overpass-api.de/api/interpreter",
        "https://maps.mail.ru/osm/tools/overpass/api/interpreter",
        "https://overpass.private.coffee/api/interpreter",
        "https://overpass.openstreetmap.fr/api/interpreter",
        "https://overpass.nchc.org.tw/api/interpreter"
    )
}

/**
 * 瓦片下载队列：层级高的先下，同层按提交顺序（近的在前）。
 * 骑得快时前面排的瓦片可能已经用不上，太久没人再要的直接丢掉，整条路线那一层不过期。
 */
private class Lane(threads: Int, private val work: (Long) -> Unit) {
    private class Job(val key: Long, val tier: Int, val order: Int, val stamp: Long)

    private val lock = ReentrantLock()
    private val ready = lock.newCondition()
    private val queue = PriorityQueue<Job>(
        compareByDescending<Job> { it.tier }.thenBy { it.order }.thenByDescending { it.stamp }
    )
    private val queued = HashMap<Long, Job>()
    private val running = HashSet<Long>()

    init {
        repeat(threads) { i ->
            Thread({ loop() }, "tile-lane-$i").apply { isDaemon = true }.start()
        }
    }

    fun offer(key: Long, tier: Int, order: Int) = lock.withLock {
        if (key in running) return@withLock
        val now = SystemClock.elapsedRealtime()
        val old = queued[key]
        if (old != null && old.tier >= tier && now - old.stamp < 5000) return@withLock
        if (old != null) queue.remove(old)
        val job = Job(key, maxOf(tier, old?.tier ?: tier), order, now)
        queued[key] = job
        queue.add(job)
        ready.signal()
    }

    fun busy() = lock.withLock { queued.size + running.size }

    fun has(key: Long) = lock.withLock { key in queued || key in running }

    private fun take(): Long {
        lock.lock()
        try {
            while (true) {
                val job = queue.poll()
                if (job == null) {
                    ready.await()
                    continue
                }
                if (queued[job.key] !== job) continue
                queued.remove(job.key)
                val age = SystemClock.elapsedRealtime() - job.stamp
                if (job.tier == OsmStore.TIER_VIEW && age > 15_000L) continue
                if (job.tier == OsmStore.TIER_AHEAD && age > 90_000L) continue
                running.add(job.key)
                return job.key
            }
        } finally {
            lock.unlock()
        }
    }

    private fun loop() {
        while (true) {
            val key = take()
            try {
                work(key)
            } catch (_: Throwable) {
            } finally {
                lock.withLock { running.remove(key) }
            }
        }
    }
}
