package com.bikehud.nav

import kotlin.math.abs
import kotlin.math.acos
import kotlin.math.cos
import kotlin.math.floor
import kotlin.math.hypot
import kotlin.math.sin
import kotlin.math.sqrt
import kotlin.math.tan

/**
 * 路线上的红绿灯、摄像头、限速。红绿灯来自高德驾车路线的分段个数加路网交叉口，其余来自已缓存的瓦片，瓦片陆续到达时重算。
 */
class RouteFeatures(val route: RideRoute) {
    class Mark(val along: Double, val type: Int, val value: Int, val x: Int, val y: Int)

    @Volatile var lights: List<Mark> = emptyList()
        private set
    @Volatile var cameras: List<Mark> = emptyList()
        private set
    @Volatile var limitMarks: List<Mark> = emptyList()
        private set
    @Volatile var builtVersion = -1
        private set
    /** 路线与支路的交叉点，按沿线距离排序。 */
    @Volatile var junctions: DoubleArray = DoubleArray(0)
        private set
    @Volatile var drive: List<Amap.DriveStep> = emptyList()
        private set

    fun setDrive(steps: List<Amap.DriveStep>) {
        drive = steps
        builtVersion = -1
    }

    private val lat0 = route.points.firstOrNull()?.lat ?: 0.0
    private val lng0 = route.points.firstOrNull()?.lng ?: 0.0
    private val kx = 111320.0 * cos(Math.toRadians(lat0))
    private val ky = 110540.0
    private val rx = DoubleArray(route.points.size) { (route.points[it].lng - lng0) * kx }
    private val ry = DoubleArray(route.points.size) { (route.points[it].lat - lat0) * ky }
    private val minX = (rx.minOrNull() ?: 0.0) - 60
    private val maxX = (rx.maxOrNull() ?: 0.0) + 60
    private val minY = (ry.minOrNull() ?: 0.0) - 60
    private val maxY = (ry.maxOrNull() ?: 0.0) + 60

    fun tileKeys(): List<Long> {
        val out = LinkedHashSet<Long>()
        val end = route.cum.lastOrNull() ?: 0.0
        var d = 0.0
        while (true) {
            out.addAll(OsmStore.keysFor(route.pose(d).first, 250.0))
            if (d >= end) break
            d = minOf(end, d + 400.0)
        }
        return out.toList()
    }

    fun rebuild(version: Int) {
        if (route.points.size < 2) return
        val steps = drive
        val lightsRaw = ArrayList<Mark>()
        val camsRaw = ArrayList<Mark>()
        val speedWays = ArrayList<Way>()
        val roads = ArrayList<Way>()
        for (k in tileKeys()) {
            val tile = OsmStore.tile(k)
            val spots = tile?.spots.orEmpty() + OsmStore.amap(k).orEmpty()
            for (s in spots) {
                if (s.type != Poi.LIGHT && s.type != Poi.CAMERA) continue
                val (along, off) = project(s.x / 1e7, s.y / 1e7) ?: continue
                if (s.type == Poi.LIGHT && off < 30) lightsRaw.add(Mark(along, Poi.LIGHT, 0, s.x, s.y))
                if (s.type == Poi.CAMERA && off < 30) camsRaw.add(Mark(along, Poi.CAMERA, s.value, s.x, s.y))
            }
            tile?.ways?.forEach {
                if (it.speed > 0 && it.cls <= OsmStore.CLS_HIGHWAY) speedWays.add(it)
                if (crossWeight(it.cls) > 0) roads.add(it)
            }
        }
        for (p in placeLights(steps, roads)) {
            val (along, off) = project(p.first, p.second) ?: continue
            if (off < 30) lightsRaw.add(Mark(along, Poi.LIGHT, 0, Geo.e7(p.first), Geo.e7(p.second)))
        }
        lights = cluster(lightsRaw, 45.0)
        cameras = cluster(camsRaw, 60.0)
        limitMarks = limits(speedWays)
        junctions = findJunctions(roads)
        if (drive === steps) builtVersion = version
    }

    /**
     * 中间还有路口时，当前提示改成直行，距离改到下一个路口。
     * 转弯本身留在 signManeuver / signDist，给第三人称的转向牌用。
     */
    fun guide(base: Progress): Progress {
        val along = base.along
        val js = junctions
        val holdingTurn = base.maneuver in 2..6
        val turnAhead = base.signManeuver in 2..6 && base.signDist >= 0
        /* 弯心前 70 米内的路口就是这次要转的路口，不能改成直行。过了弯心就放开，让下一条顶上。 */
        if (holdingTurn && turnAhead && base.signDist <= 70.0) return base
        val horizon = if (turnAhead) along + base.signDist else along + base.remain
        var at = Double.POSITIVE_INFINITY
        if (base.maneuver !in 2..6) {
            val stepAt = along + base.distTurn
            if (stepAt < horizon - 22.0) at = stepAt
        }
        if (js.isNotEmpty()) {
            val minAt = along - 8.0
            val limit = horizon - if (turnAhead) 70.0 else 15.0
            var lo = 0
            var hi = js.size
            while (lo < hi) {
                val mid = (lo + hi) ushr 1
                if (js[mid] <= minAt) lo = mid + 1 else hi = mid
            }
            if (lo < js.size && js[lo] < limit && js[lo] < at) at = js[lo]
        }
        if (at == Double.POSITIVE_INFINITY) return base
        val shown = if (maneuverWord(base.name)) "直行" else base.name
        return base.copy(distTurn = (at - along).coerceAtLeast(0.0), maneuver = 1, name = shown)
    }

    /** 路线穿过支路的位置。同一路口的多次相交合成一个。 */
    private fun findJunctions(roads: List<Way>): DoubleArray {
        val nseg = rx.size - 1
        if (nseg < 1 || roads.isEmpty()) return DoubleArray(0)
        val cell = 80.0
        val lists = HashMap<Long, ArrayList<Int>>()
        for (i in 0 until nseg) {
            val ix0 = floor(minOf(rx[i], rx[i + 1]) / cell).toInt()
            val ix1 = floor(maxOf(rx[i], rx[i + 1]) / cell).toInt()
            val iy0 = floor(minOf(ry[i], ry[i + 1]) / cell).toInt()
            val iy1 = floor(maxOf(ry[i], ry[i + 1]) / cell).toInt()
            for (ix in ix0..ix1) {
                for (iy in iy0..iy1) {
                    lists.getOrPut(cellKey(ix, iy)) { ArrayList(4) }.add(i)
                }
            }
        }
        val stamp = IntArray(nseg)
        var gen = 0
        val hits = ArrayList<Double>()
        for (w in roads) {
            val m = w.size
            if (m < 2) continue
            for (j in 0 until m - 1) {
                val ax = (w.xy[j * 2] / 1e7 - lng0) * kx
                val ay = (w.xy[j * 2 + 1] / 1e7 - lat0) * ky
                val bx = (w.xy[j * 2 + 2] / 1e7 - lng0) * kx
                val by = (w.xy[j * 2 + 3] / 1e7 - lat0) * ky
                if (maxOf(ax, bx) < minX || minOf(ax, bx) > maxX || maxOf(ay, by) < minY || minOf(ay, by) > maxY) continue
                gen++
                if (gen == Int.MAX_VALUE) {
                    stamp.fill(0)
                    gen = 1
                }
                val ix0 = floor(minOf(ax, bx) / cell).toInt() - 1
                val ix1 = floor(maxOf(ax, bx) / cell).toInt() + 1
                val iy0 = floor(minOf(ay, by) / cell).toInt() - 1
                val iy1 = floor(maxOf(ay, by) / cell).toInt() + 1
                for (ix in ix0..ix1) {
                    for (iy in iy0..iy1) {
                        val segs = lists[cellKey(ix, iy)] ?: continue
                        for (i in segs) {
                            if (stamp[i] == gen) continue
                            stamp[i] = gen
                            val t = cross(rx[i], ry[i], rx[i + 1], ry[i + 1], ax, ay, bx, by) ?: continue
                            val along = route.cum[i] + t * (route.cum[i + 1] - route.cum[i])
                            if (along > 8) hits.add(along)
                        }
                    }
                }
            }
        }
        if (hits.isEmpty()) return DoubleArray(0)
        hits.sort()
        val out = ArrayList<Double>(hits.size)
        for (h in hits) {
            val last = out.lastOrNull()
            if (last != null && h - last < 32.0) continue
            out.add(h)
        }
        return out.toDoubleArray()
    }

    private fun cellKey(ix: Int, iy: Int): Long = (ix.toLong() shl 32) xor (iy.toLong() and 0xffffffffL)

    private fun crossWeight(cls: Int) = when (cls) {
        OsmStore.CLS_MAJOR -> 4.0
        OsmStore.CLS_HIGHWAY, OsmStore.CLS_STREET -> 3.0
        OsmStore.CLS_MINOR -> 1.0
        else -> 0.0
    }

    private class Cand(val x: Double, val y: Double, val pos: Double, var score: Double)

    /** 每段驾车路线按红绿灯个数挑路口：段尾转弯的路口最先，其次是和高等级道路的交叉口。返回 (lng, lat)。 */
    private fun placeLights(steps: List<Amap.DriveStep>, roads: List<Way>): List<Pair<Double, Double>> {
        if (steps.isEmpty()) return emptyList()
        val out = ArrayList<Pair<Double, Double>>()
        for (st in steps) {
            if (st.lights <= 0) continue
            val n = st.poly.size
            val sx = DoubleArray(n) { (st.poly[it].lng - lng0) * kx }
            val sy = DoubleArray(n) { (st.poly[it].lat - lat0) * ky }
            val sc = DoubleArray(n)
            for (i in 1 until n) sc[i] = sc[i - 1] + hypot(sx[i] - sx[i - 1], sy[i] - sy[i - 1])
            val len = sc[n - 1]
            val bx0 = sx.min() - 5
            val bx1 = sx.max() + 5
            val by0 = sy.min() - 5
            val by1 = sy.max() + 5
            val end = Cand(sx[n - 1], sy[n - 1], len, if (st.turn) 6.0 else 2.5)
            val cands = arrayListOf(end)
            for (w in roads) {
                val wt = crossWeight(w.cls)
                for (j in 0 until w.size - 1) {
                    val ax = (w.xy[j * 2] / 1e7 - lng0) * kx
                    val ay = (w.xy[j * 2 + 1] / 1e7 - lat0) * ky
                    val bx = (w.xy[j * 2 + 2] / 1e7 - lng0) * kx
                    val by = (w.xy[j * 2 + 3] / 1e7 - lat0) * ky
                    if (maxOf(ax, bx) < bx0 || minOf(ax, bx) > bx1 || maxOf(ay, by) < by0 || minOf(ay, by) > by1) continue
                    for (i in 0 until n - 1) {
                        val hit = cross(sx[i], sy[i], sx[i + 1], sy[i + 1], ax, ay, bx, by) ?: continue
                        val pos = sc[i] + hit * (sc[i + 1] - sc[i])
                        if (pos < 25) continue
                        val px = sx[i] + hit * (sx[i + 1] - sx[i])
                        val py = sy[i] + hit * (sy[i + 1] - sy[i])
                        val near = cands.firstOrNull { abs(it.pos - pos) < 35 }
                        if (near != null) {
                            near.score = maxOf(near.score, if (near === end) near.score + wt * 0.5 else wt) + 0.3
                        } else {
                            cands.add(Cand(px, py, pos, wt))
                        }
                    }
                }
            }
            val picked = ArrayList<Cand>()
            for (c in cands.sortedByDescending { it.score }) {
                if (picked.size >= st.lights) break
                if (picked.any { abs(it.pos - c.pos) < 50 }) continue
                picked.add(c)
            }
            for (c in picked) out.add((lng0 + c.x / kx) to (lat0 + c.y / ky))
        }
        return out
    }

    /** 两线段相交且夹角大于 25° 时，返回交点在第一条线段上的比例。 */
    private fun cross(x1: Double, y1: Double, x2: Double, y2: Double, x3: Double, y3: Double, x4: Double, y4: Double): Double? {
        val dx1 = x2 - x1
        val dy1 = y2 - y1
        val dx2 = x4 - x3
        val dy2 = y4 - y3
        val den = dx1 * dy2 - dy1 * dx2
        val l1 = hypot(dx1, dy1)
        val l2 = hypot(dx2, dy2)
        if (l1 < 0.5 || l2 < 0.5 || abs(den) < l1 * l2 * 0.42) return null
        val t = ((x3 - x1) * dy2 - (y3 - y1) * dx2) / den
        val u = ((x3 - x1) * dy1 - (y3 - y1) * dx1) / den
        if (t < 0 || t > 1 || u < -0.02 || u > 1.02) return null
        return t
    }

    /** (距离, 剩余个数)；没有则 null。 */
    fun lightAhead(along: Double): Pair<Double, Int>? {
        val list = lights
        val idx = list.indexOfFirst { it.along > along - 5 }
        if (idx < 0) return null
        return (list[idx].along - along).coerceAtLeast(0.0) to (list.size - idx)
    }

    fun cameraAhead(along: Double): Double? {
        return cameras.firstOrNull { it.along > along - 5 }?.let { (it.along - along).coerceAtLeast(0.0) }
    }

    fun limitAt(along: Double): Int {
        val marks = limitMarks
        var v = 0
        for (m in marks) {
            if (m.along > along + 15) break
            v = m.value
        }
        return v
    }

    private fun cluster(src: List<Mark>, gap: Double): List<Mark> {
        val sorted = src.sortedBy { it.along }
        val out = ArrayList<Mark>()
        for (m in sorted) {
            val last = out.lastOrNull()
            if (last != null && m.along - last.along < gap) continue
            out.add(m)
        }
        return out
    }

    private fun limits(ways: List<Way>): List<Mark> {
        if (ways.isEmpty()) return emptyList()
        val end = route.cum.last()
        val samples = ArrayList<Pair<Double, Int>>()
        var d = 0.0
        while (d <= end) {
            val p = route.pose(d).first
            samples.add(d to nearestSpeed(ways, p))
            d += 30.0
        }
        val out = ArrayList<Mark>()
        var cur = 0
        for (i in samples.indices) {
            val v = samples[i].second
            val stable = v == samples.getOrNull(i + 1)?.second || i == samples.lastIndex
            if (v != cur && stable) {
                cur = v
                if (v > 0) {
                    val p = route.pose(samples[i].first).first
                    out.add(Mark(samples[i].first, Poi.LIMIT, v, Geo.e7(p.lng), Geo.e7(p.lat)))
                } else {
                    out.add(Mark(samples[i].first, Poi.LIMIT, 0, 0, 0))
                }
            }
        }
        return out
    }

    private fun nearestSpeed(ways: List<Way>, p: LatLng): Int {
        val px = (p.lng - lng0) * kx
        val py = (p.lat - lat0) * ky
        var best = 14.0 * 14.0
        var v = 0
        for (w in ways) {
            for (i in 0 until w.size - 1) {
                val ax = (w.xy[i * 2] / 1e7 - lng0) * kx
                val ay = (w.xy[i * 2 + 1] / 1e7 - lat0) * ky
                val bx = (w.xy[i * 2 + 2] / 1e7 - lng0) * kx
                val by = (w.xy[i * 2 + 3] / 1e7 - lat0) * ky
                if (px < minOf(ax, bx) - 14 || px > maxOf(ax, bx) + 14) continue
                if (py < minOf(ay, by) - 14 || py > maxOf(ay, by) + 14) continue
                val d = segDist2(px, py, ax, ay, bx, by).second
                if (d < best) {
                    best = d
                    v = w.speed
                }
            }
        }
        return v
    }

    /** 点投影到路线：(沿线距离, 偏离米数)。 */
    fun project(lng: Double, lat: Double): Pair<Double, Double>? {
        val px = (lng - lng0) * kx
        val py = (lat - lat0) * ky
        if (px < minX || px > maxX || py < minY || py > maxY) return null
        var best = Double.MAX_VALUE
        var along = 0.0
        for (i in 0 until rx.size - 1) {
            val (t, d) = segDist2(px, py, rx[i], ry[i], rx[i + 1], ry[i + 1])
            if (d < best) {
                best = d
                along = route.cum[i] + t * (route.cum[i + 1] - route.cum[i])
            }
        }
        return along to sqrt(best)
    }

    private fun segDist2(px: Double, py: Double, ax: Double, ay: Double, bx: Double, by: Double): Pair<Double, Double> {
        val dx = bx - ax
        val dy = by - ay
        val len2 = dx * dx + dy * dy
        val t = if (len2 < 1e-6) 0.0 else (((px - ax) * dx + (py - ay) * dy) / len2).coerceIn(0.0, 1.0)
        val ex = px - ax - dx * t
        val ey = py - ay - dy * t
        return t to (ex * ex + ey * ey)
    }
}

object Sun {
    /** 日落后到日出前算夜间，前后各留 15 分钟。 */
    fun isNight(lat: Double, lng: Double, nowMs: Long = System.currentTimeMillis()): Boolean {
        val cal = java.util.Calendar.getInstance(java.util.TimeZone.getTimeZone("UTC"))
        cal.timeInMillis = nowMs
        val doy = cal.get(java.util.Calendar.DAY_OF_YEAR)
        val minUtc = cal.get(java.util.Calendar.HOUR_OF_DAY) * 60 + cal.get(java.util.Calendar.MINUTE)
        val g = 2 * Math.PI / 365.0 * (doy - 1 + (minUtc / 60.0 - 12) / 24.0)
        val eq = 229.18 * (0.000075 + 0.001868 * cos(g) - 0.032077 * sin(g) - 0.014615 * cos(2 * g) - 0.040849 * sin(2 * g))
        val decl = 0.006918 - 0.399912 * cos(g) + 0.070257 * sin(g) - 0.006758 * cos(2 * g) +
            0.000907 * sin(2 * g) - 0.002697 * cos(3 * g) + 0.00148 * sin(3 * g)
        val latR = Math.toRadians(lat)
        val c = cos(Math.toRadians(90.833)) / (cos(latR) * cos(decl)) - tan(latR) * tan(decl)
        if (c >= 1) return true
        if (c <= -1) return false
        val ha = Math.toDegrees(acos(c))
        val rise = 720 - 4 * (lng + ha) - eq + 15
        val set = 720 - 4 * (lng - ha) - eq - 15
        val dayLen = ((set - rise) % 1440 + 1440) % 1440
        val t = ((minUtc - rise) % 1440 + 1440) % 1440
        return t >= dayLen
    }
}
