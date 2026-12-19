package com.bikehud.nav

import java.io.ByteArrayOutputStream
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.roundToInt
import kotlin.math.sqrt

/**
 * 把缓存里的瓦片、路线和兴趣点打成一帧 v3 原始记录（发送前再整体 deflate）。
 * 坐标是相对帧中心的米，和固件 111320·cos(lat) / 110540 同一换算。
 */
object MapVec {
    class Options(
        val poiMask: Set<Int>,
        val buildings: Boolean,
        val halfM: Double = 1700.0
    )

    class Packet(
        val raw: ByteArray,
        val shapes: Int,
        val points: Int,
        val pois: Int,
        val labels: Int,
        val tilesReady: Int,
        val tilesTotal: Int
    )

    private const val MAX_PTS = 19800
    private const val MAX_SHAPES = 3700
    private const val ROUTE_PTS = 2400
    private const val MAX_POIS = 230
    private const val MAX_LABELS = 46
    private const val MAX_RAW = 190_000
    private const val NAME_BYTES = 24

    private class Cand(val cls: Int, val pts: IntArray, val score: Double, val h: Int = 0)
    private const val CLS_BUILDING_H = 22
    private class PoiOut(val type: Int, val e: Int, val n: Int, val value: Int, val flags: Int, val name: String, val score: Double)

    internal fun build(
        center: LatLng,
        rider: LatLng,
        route: RideRoute?,
        features: RouteFeatures?,
        riderAlong: Double,
        opts: Options,
        terrain: Terrain? = null
    ): Packet {
        val cosLat = cos(Math.toRadians(center.lat))
        val kx = 111320.0 * cosLat
        val ky = 110540.0
        val half = opts.halfM
        val keys = OsmStore.keysFor(center, half + 80)
        val tiles = keys.mapNotNull { OsmStore.tile(it) }
        val riderE = (rider.lng - center.lng) * kx
        val riderN = (rider.lat - center.lat) * ky

        fun ex(x: Int) = (x / 1e7 - center.lng) * kx
        fun ny(y: Int) = (y / 1e7 - center.lat) * ky

        val spots = ArrayList<Spot>()
        for (k in keys) OsmStore.amap(k)?.let { spots.addAll(it) }
        val stations = (spots.asSequence() + tiles.asSequence().flatMap { it.spots.asSequence() })
            .filter { it.type == Poi.SUBWAY }
            .map { ex(it.x) to ny(it.y) }.distinct().toList()
        val cands = ArrayList<Cand>()
        val roadNames = HashMap<String, Triple<Double, Double, Double>>()
        val seenWays = HashSet<Long>()
        val pad = 60.0
        for (tile in tiles) {
            for (w in tile.ways) {
                if (!seenWays.add(w.id)) continue
                if (w.cls == OsmStore.CLS_BUILDING && !opts.buildings) continue
                val n = w.size
                val es = DoubleArray(n)
                val ns = DoubleArray(n)
                var minE = Double.MAX_VALUE
                var maxE = -Double.MAX_VALUE
                var minN = Double.MAX_VALUE
                var maxN = -Double.MAX_VALUE
                for (i in 0 until n) {
                    es[i] = ex(w.xy[i * 2])
                    ns[i] = ny(w.xy[i * 2 + 1])
                    if (es[i] < minE) minE = es[i]
                    if (es[i] > maxE) maxE = es[i]
                    if (ns[i] < minN) minN = ns[i]
                    if (ns[i] > maxN) maxN = ns[i]
                }
                if (maxE < -half - pad || minE > half + pad || maxN < -half - pad || minN > half + pad) continue
                val area = isArea(w.cls)
                if (area) {
                    // Some tiles strip underground tags. Only suppress low, platform-sized
                    // footprints containing a station, never all buildings near an entrance.
                    if (w.cls == OsmStore.CLS_BUILDING && w.speed <= 5 && n >= 3 &&
                        maxOf(maxE - minE, maxN - minN) >= 80 && stations.any { (x, y) ->
                            x in minE..maxE && y in minN..maxN && containsStation(es, ns, x, y)
                        }) continue
                    if (maxE - minE > 6000 || maxN - minN > 6000) continue
                    if (w.cls == OsmStore.CLS_BUILDING && maxE - minE < 4 && maxN - minN < 4) continue
                    val d = distTo(es, ns, riderE, riderN)
                    if (w.cls == OsmStore.CLS_BUILDING && d > 900) continue
                    val pts = quantize(simplify(es, ns, 0, n, epsOf(w.cls)))
                    if (pts.size >= 6) cands.add(Cand(w.cls, pts, d * weight(w.cls), if (w.cls == OsmStore.CLS_BUILDING) w.speed else 0))
                    continue
                }
                var i = 0
                while (i < n) {
                    while (i < n && !inside(es[i], ns[i], half + pad)) i++
                    if (i >= n) break
                    val start = (i - 1).coerceAtLeast(0)
                    while (i < n && inside(es[i], ns[i], half + pad)) i++
                    val end = (i + 1).coerceAtMost(n)
                    if (end - start >= 2) {
                        val pts = quantize(simplify(es, ns, start, end, epsOf(w.cls)))
                        if (pts.size >= 4) {
                            val d = distTo(es, ns, riderE, riderN, start, end)
                            if (w.cls != OsmStore.CLS_NAMELINE) cands.add(Cand(w.cls, pts, d * weight(w.cls)))
                            if (w.name.length >= 2) {
                                val mid = (start + end) / 2
                                val prev = roadNames[w.name]
                                if (prev == null || d < prev.third) roadNames[w.name] = Triple(es[mid], ns[mid], d)
                            }
                        }
                    }
                }
            }
        }

        val buf = ByteArrayOutputStream(64 * 1024)
        var shapes = 0
        var points = 0

        for (piece in routePieces(route, riderAlong, center, kx, ky)) {
            if (points + piece.pts.size / 2 > ROUTE_PTS) break
            points += emitShape(buf, piece.cls, piece.pts)
            shapes += (piece.pts.size / 2 + 253) / 254
        }

        cands.sortBy { it.score }
        for (c in cands) {
            val np = c.pts.size / 2
            if (points + np > MAX_PTS) continue
            if (shapes + (np + 253) / 254 > MAX_SHAPES) break
            if (buf.size() > MAX_RAW - 12000) break
            points += emitShape(buf, c.cls, c.pts, c.h)
            shapes += (np + 253) / 254
        }

        val pois = collectPois(spots, tiles, features, riderAlong, center, kx, ky, riderE, riderN, half, opts)
        var poiCount = 0
        for (p in pois) {
            if (poiCount >= MAX_POIS || buf.size() > MAX_RAW - 2000) break
            buf.write(OsmStore.CLS_POI)
            buf.write(p.type)
            zz(buf, p.e)
            zz(buf, p.n)
            buf.write(p.value.coerceIn(0, 255))
            buf.write(p.flags)
            name(buf, p.name)
            poiCount++
        }

        val labels = ArrayList<Triple<Double, Double, String>>()
        val labelSeen = HashSet<String>()
        val areaLabels = tiles.flatMap { t -> t.spots.filter { it.type == Poi.LABEL } }
            .map { Triple(ex(it.x), ny(it.y), it.name) }
            .filter { inside(it.first, it.second, half) }
            .sortedBy { hyp(it.first - riderE, it.second - riderN) }
        for (l in areaLabels) {
            if (labels.size >= 30) break
            if (labelSeen.add(l.third)) labels.add(l)
        }
        val roads = roadNames.entries.sortedBy { it.value.third }
        for ((nm, v) in roads) {
            if (labels.size >= MAX_LABELS) break
            if (inside(v.first, v.second, half) && labelSeen.add(nm)) labels.add(Triple(v.first, v.second, nm))
        }
        for ((e, n, nm) in labels) {
            buf.write(OsmStore.CLS_LABEL)
            zz(buf, e.roundToInt())
            zz(buf, n.roundToInt())
            name(buf, nm)
        }
        // Optional record 23, negotiated with firmware 2.5+. Fixed 49 x 49, signed LE metres.
        if (terrain != null && buf.size() > 0 && buf.size() + 5 + terrain.meters.size * 2 <= MAX_RAW) {
            fun i16(v: Int) {
                buf.write(v and 255)
                buf.write((v ushr 8) and 255)
            }
            buf.write(23)
            i16(((terrain.center.lng - center.lng) * kx).roundToInt())
            i16(((terrain.center.lat - center.lat) * ky).roundToInt())
            terrain.meters.forEach { i16(it.toInt()) }
        }
        return Packet(buf.toByteArray(), shapes, points, poiCount, labels.size, tiles.size, keys.size)
    }

    private fun collectPois(
        spots: MutableList<Spot>,
        tiles: List<Tile>,
        features: RouteFeatures?,
        riderAlong: Double,
        center: LatLng,
        kx: Double,
        ky: Double,
        riderE: Double,
        riderN: Double,
        half: Double,
        opts: Options
    ): List<PoiOut> {
        fun ex(x: Int) = (x / 1e7 - center.lng) * kx
        fun ny(y: Int) = (y / 1e7 - center.lat) * ky
        val out = ArrayList<PoiOut>()
        val mask = opts.poiMask

        if (features != null) {
            val marks = features.lights + features.cameras + features.limitMarks.filter { it.value > 0 }
            for (m in marks) {
                if (m.type !in mask) continue
                if (m.along < riderAlong - 200) continue
                val e = ex(m.x)
                val n = ny(m.y)
                if (!inside(e, n, half)) continue
                val ahead = m.along >= riderAlong - 10
                out.add(PoiOut(m.type, e.roundToInt(), n.roundToInt(), m.value, if (ahead) 1 else 0, "",
                    -1e6 + Poi.rank(m.type) * 1e4 + abs(m.along - riderAlong)))
            }
        }

        val amapCount = spots.size
        for (t in tiles) {
            for (s in t.spots) {
                if (s.type == Poi.LABEL) continue
                if (s.type in OsmStore.AMAP_TYPES && nearSame(spots, amapCount, s)) continue
                spots.add(s)
            }
        }
        var offLights = 0
        var offCams = 0
        val kept = ArrayList<PoiOut>()
        for (s in spots) {
            if (s.type !in mask) continue
            val e = ex(s.x)
            val n = ny(s.y)
            if (!inside(e, n, half)) continue
            if (features != null && (s.type == Poi.LIGHT || s.type == Poi.CAMERA)) {
                val pr = features.project(s.x / 1e7, s.y / 1e7)
                if (pr != null && pr.second < 30) continue
            }
            val gap = if (s.type == Poi.LIGHT) 35.0 else if (s.name.isEmpty()) 25.0 else 80.0
            val dupe = kept.any {
                it.type == s.type && (s.type == Poi.LIGHT || it.name == s.name) &&
                    abs(it.e - e) < gap && abs(it.n - n) < gap
            }
            if (dupe) continue
            var flags = 0
            if (features != null) {
                val pr = features.project(s.x / 1e7, s.y / 1e7)
                if (pr != null && pr.second < 35 && pr.first > riderAlong - 20) flags = 1
            }
            val d = hyp(e - riderE, n - riderN)
            val showName = if (s.type in NAMED) s.name else ""
            kept.add(PoiOut(s.type, e.roundToInt(), n.roundToInt(), s.value, flags, showName,
                Poi.rank(s.type) * 60.0 + d - flags * 600.0))
        }
        kept.sortBy { it.score }
        for (p in kept) {
            if (p.flags == 0 && p.type == Poi.LIGHT && ++offLights > OFF_ROUTE_LIGHTS) continue
            if (p.flags == 0 && p.type == Poi.CAMERA && ++offCams > OFF_ROUTE_CAMS) continue
            out.add(p)
        }
        out.sortBy { it.score }
        return out
    }

    private const val OFF_ROUTE_LIGHTS = 40
    private const val OFF_ROUTE_CAMS = 15

    /** 高德里已有的点：同类且相距 80 米内，或同名且相距 300 米内。 */
    private fun nearSame(src: List<Spot>, n: Int, s: Spot): Boolean {
        for (i in 0 until n) {
            val a = src[i]
            if (a.type != s.type) continue
            val dx = abs(a.x - s.x)
            val dy = abs(a.y - s.y)
            if (dx < 9000 && dy < 7200) return true
            if (a.name == s.name && s.name.isNotEmpty() && dx < 34000 && dy < 27000) return true
        }
        return false
    }

    private val NAMED = setOf(Poi.SUBWAY, Poi.MARKET, Poi.HOSPITAL, Poi.SIGHT, Poi.SCHOOL, Poi.STORE, Poi.BUS, Poi.TOILET, Poi.FUEL)

    private class Piece(val cls: Int, val pts: IntArray)

    /** 路线按坡度拆成几段。没有高程时整段仍是普通路线色。 */
    private fun routePieces(route: RideRoute?, riderAlong: Double, center: LatLng, kx: Double, ky: Double): List<Piece> {
        if (route == null || route.points.size < 2 || route.cum.size < 2) return emptyList()
        val from = (riderAlong - 1500.0).coerceAtLeast(0.0)
        val limit = 9000.0
        val along = ArrayList<Double>()
        val es = ArrayList<Double>()
        val ns = ArrayList<Double>()
        fun add(a: Double, p: LatLng) {
            along.add(a)
            es.add((p.lng - center.lng) * kx)
            ns.add((p.lat - center.lat) * ky)
        }
        add(from, route.pose(from).first)
        for (i in route.points.indices) {
            if (route.cum[i] > from) add(route.cum[i], route.points[i])
        }
        val out = ArrayList<Piece>()
        var i = 0
        val n = es.size
        val ea = es.toDoubleArray()
        val na = ns.toDoubleArray()
        val grade = route.grade
        while (i < n) {
            while (i < n && !inside(ea[i], na[i], limit)) i++
            if (i >= n) break
            val start = (i - 1).coerceAtLeast(0)
            while (i < n && inside(ea[i], na[i], limit)) i++
            val end = (i + 1).coerceAtMost(n)
            if (end - start >= 2) emitRuns(out, ea, na, along, start, end, grade)
        }
        return out
    }

    private fun emitRuns(
        out: ArrayList<Piece>,
        ea: DoubleArray,
        na: DoubleArray,
        along: ArrayList<Double>,
        start: Int,
        end: Int,
        grade: GradeProfile?
    ) {
        var run = start
        var cls = routeCls(grade, along[start])
        for (k in start + 1 until end) {
            val c = routeCls(grade, along[k])
            if (c != cls) {
                pushPiece(out, ea, na, run, k + 1, cls)
                run = k
                cls = c
            }
        }
        pushPiece(out, ea, na, run, end, cls)
    }

    private fun routeCls(grade: GradeProfile?, along: Double) = when (grade?.kindAt(along)) {
        Grade.UP -> OsmStore.CLS_CLIMB
        Grade.DOWN -> OsmStore.CLS_DESCEND
        else -> OsmStore.CLS_ROUTE
    }

    private fun pushPiece(out: ArrayList<Piece>, ea: DoubleArray, na: DoubleArray, start: Int, end: Int, cls: Int) {
        if (end - start < 2) return
        var eps = 1.5
        var pts = quantize(simplify(ea, na, start, end, eps))
        while (pts.size / 2 > ROUTE_PTS && eps < 40) {
            eps *= 2
            pts = quantize(simplify(ea, na, start, end, eps))
        }
        if (pts.size >= 4) out.add(Piece(cls, pts))
    }

    /** 超过 255 点的折线拆成首尾相接的几段；返回写入的点数。 */
    private fun emitShape(buf: ByteArrayOutputStream, cls: Int, pts: IntArray, h: Int = 0): Int {
        val total = pts.size / 2
        var start = 0
        var written = 0
        while (start < total - 1) {
            val n = minOf(255, total - start)
            if (cls == OsmStore.CLS_BUILDING && h > 0) {
                buf.write(CLS_BUILDING_H)
                buf.write(h)
            } else {
                buf.write(cls)
            }
            buf.write(n)
            var px = 0
            var py = 0
            for (k in start until start + n) {
                val x = pts[k * 2]
                val y = pts[k * 2 + 1]
                zz(buf, x - px)
                zz(buf, y - py)
                px = x
                py = y
            }
            written += n
            if (start + n >= total) break
            start += n - 1
        }
        return written
    }

    private fun zz(buf: ByteArrayOutputStream, v: Int) {
        var u = (v shl 1) xor (v shr 31)
        while (u and 0x7f.inv() != 0) {
            buf.write((u and 0x7f) or 0x80)
            u = u ushr 7
        }
        buf.write(u)
    }

    private fun name(buf: ByteArrayOutputStream, text: String) {
        val raw = text.toByteArray(Charsets.UTF_8)
        val len = Proto.utf8Fit(raw, NAME_BYTES)
        buf.write(len)
        buf.write(raw, 0, len)
    }

    private fun isArea(cls: Int) = cls == OsmStore.CLS_BUILDING || cls == OsmStore.CLS_PARK ||
        cls == OsmStore.CLS_WATER || cls == OsmStore.CLS_BLOCK || cls == OsmStore.CLS_WOOD || cls == OsmStore.CLS_GRASS

    private fun epsOf(cls: Int) = when (cls) {
        OsmStore.CLS_HIGHWAY, OsmStore.CLS_MAJOR -> 2.5
        OsmStore.CLS_STREET, OsmStore.CLS_CYCLE -> 3.0
        OsmStore.CLS_MINOR, OsmStore.CLS_PATH -> 3.5
        OsmStore.CLS_RAIL, OsmStore.CLS_STREAM -> 4.0
        OsmStore.CLS_BUILDING -> 1.5
        OsmStore.CLS_BLOCK -> 5.0
        else -> 3.0
    }

    /** 越小越先装进预算：主干道远处也要，建筑只要近处的。 */
    private fun weight(cls: Int) = when (cls) {
        OsmStore.CLS_HIGHWAY -> 0.35
        OsmStore.CLS_MAJOR -> 0.45
        OsmStore.CLS_STREET -> 0.75
        OsmStore.CLS_WATER -> 0.8
        OsmStore.CLS_CYCLE -> 0.9
        OsmStore.CLS_PARK, OsmStore.CLS_WOOD -> 1.0
        OsmStore.CLS_STREAM -> 1.1
        OsmStore.CLS_GRASS -> 1.4
        OsmStore.CLS_MINOR -> 1.25
        OsmStore.CLS_RAIL -> 1.3
        OsmStore.CLS_PATH -> 1.5
        OsmStore.CLS_BLOCK -> 1.6
        else -> 2.2
    }

    private fun containsStation(xs: DoubleArray, ys: DoubleArray, x: Double, y: Double): Boolean {
        var hit = false
        var j = xs.lastIndex
        for (i in xs.indices) {
            if ((ys[i] > y) != (ys[j] > y) &&
                x < xs[i] + (xs[j] - xs[i]) * (y - ys[i]) / (ys[j] - ys[i])) hit = !hit
            j = i
        }
        return hit
    }

    private fun inside(e: Double, n: Double, half: Double) = e >= -half && e <= half && n >= -half && n <= half

    private fun hyp(a: Double, b: Double) = sqrt(a * a + b * b)

    private fun distTo(es: DoubleArray, ns: DoubleArray, e: Double, n: Double, from: Int = 0, to: Int = es.size): Double {
        var best = Double.MAX_VALUE
        for (i in from until to) {
            val dx = es[i] - e
            val dy = ns[i] - n
            val d = dx * dx + dy * dy
            if (d < best) best = d
        }
        return sqrt(best) + 1.0
    }

    private fun quantize(src: List<Int>): IntArray = src.toIntArray()

    /** Douglas-Peucker 后取整成米，去掉重复点；返回 x,y 交错。 */
    private fun simplify(es: DoubleArray, ns: DoubleArray, from: Int, to: Int, eps: Double): List<Int> {
        val n = to - from
        if (n < 2) return emptyList()
        val keep = BooleanArray(n)
        keep[0] = true
        keep[n - 1] = true
        val limit = eps * eps
        val stack = ArrayDeque<Long>()
        stack.addLast(0L shl 32 or (n - 1).toLong())
        while (stack.isNotEmpty()) {
            val top = stack.removeLast()
            val a = (top shr 32).toInt()
            val b = top.toInt()
            if (b <= a + 1) continue
            val ax = es[from + a]
            val ay = ns[from + a]
            val dx = es[from + b] - ax
            val dy = ns[from + b] - ay
            val len2 = dx * dx + dy * dy
            var max = 0.0
            var idx = a
            for (i in a + 1 until b) {
                val px = es[from + i] - ax
                val py = ns[from + i] - ay
                val d = if (len2 < 1e-6) {
                    px * px + py * py
                } else {
                    val t = ((px * dx + py * dy) / len2).coerceIn(0.0, 1.0)
                    val qx = px - dx * t
                    val qy = py - dy * t
                    qx * qx + qy * qy
                }
                if (d > max) {
                    max = d
                    idx = i
                }
            }
            if (max > limit) {
                keep[idx] = true
                stack.addLast(a.toLong() shl 32 or idx.toLong())
                stack.addLast(idx.toLong() shl 32 or b.toLong())
            }
        }
        val out = ArrayList<Int>(n * 2)
        var lx = Int.MIN_VALUE
        var ly = Int.MIN_VALUE
        for (i in 0 until n) {
            if (!keep[i]) continue
            val x = es[from + i].roundToInt().coerceIn(-32000, 32000)
            val y = ns[from + i].roundToInt().coerceIn(-32000, 32000)
            if (x == lx && y == ly) continue
            out.add(x)
            out.add(y)
            lx = x
            ly = y
        }
        return out
    }
}
