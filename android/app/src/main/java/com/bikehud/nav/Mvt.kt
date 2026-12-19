package com.bikehud.nav

import kotlin.math.atan
import kotlin.math.sinh

/**
 * OpenMapTiles 结构的 z14 矢量瓦片（Mapbox Vector Tile protobuf）解码成 Way / Spot。
 * 只取码表用得到的图层和类别。
 */
object Mvt {
    private class Reader(val b: ByteArray, var p: Int, val end: Int) {
        fun more() = p < end

        fun varint(): Long {
            var r = 0L
            var s = 0
            while (true) {
                val c = b[p++].toInt() and 0xff
                r = r or ((c and 0x7f).toLong() shl s)
                if (c < 0x80) return r
                s += 7
            }
        }

        fun sub(): Reader {
            val n = varint().toInt()
            val r = Reader(b, p, p + n)
            p += n
            return r
        }

        fun string(): String {
            val n = varint().toInt()
            val s = String(b, p, n, Charsets.UTF_8)
            p += n
            return s
        }

        fun skip(type: Int) {
            when (type) {
                0 -> varint()
                1 -> p += 8
                2 -> p += varint().toInt()
                5 -> p += 4
                else -> throw IllegalStateException("bad wire type $type")
            }
        }

        fun packed(): IntArray {
            val r = sub()
            val out = ArrayList<Int>()
            while (r.more()) out.add(r.varint().toInt())
            return out.toIntArray()
        }
    }

    private class Feature(val tags: Map<String, Any>, val type: Int, val geom: IntArray)

    fun decode(key: Long, tx: Int, ty: Int, z: Int, data: ByteArray): Tile {
        val ways = ArrayList<Way>()
        val spots = ArrayList<Spot>()
        val n = (1 shl z).toDouble()
        val base = (1L shl 62) or (((tx.toLong() shl 15) or ty.toLong()) shl 22)
        var seq = 0L
        val root = Reader(data, 0, data.size)
        while (root.more()) {
            val k = root.varint().toInt()
            if (k shr 3 != 3 || k and 7 != 2) {
                root.skip(k and 7)
                continue
            }
            val layer = root.sub()
            var name = ""
            var extent = 4096
            val keys = ArrayList<String>()
            val values = ArrayList<Any>()
            val raw = ArrayList<Reader>()
            while (layer.more()) {
                val lk = layer.varint().toInt()
                when (lk shr 3) {
                    1 -> name = layer.string()
                    2 -> raw.add(layer.sub())
                    3 -> keys.add(layer.string())
                    4 -> values.add(value(layer.sub()))
                    5 -> extent = layer.varint().toInt()
                    else -> layer.skip(lk and 7)
                }
            }
            if (name !in LAYERS) continue
            for (fr in raw) {
                val f = feature(fr, keys, values) ?: continue
                val rings = geometry(f.geom, f.type)
                fun toLngLat(px: Int, py: Int): Pair<Double, Double> {
                    val lng = (tx + px.toDouble() / extent) / n * 360.0 - 180.0
                    val lat = Math.toDegrees(atan(sinh(Math.PI * (1 - 2 * (ty + py.toDouble() / extent) / n))))
                    val g = Geo.wgsToGcj(lng, lat)
                    return g.lng to g.lat
                }
                fun parts(minPts: Int): List<List<Pair<Double, Double>>> =
                    rings.filter { it.size / 2 >= minPts }.map { ring ->
                        (0 until ring.size / 2).map { toLngLat(ring[it * 2], ring[it * 2 + 1]) }
                    }
                val tags = f.tags
                val cls = str(tags, "class")
                val sub = str(tags, "subclass")
                when (name) {
                    "transportation" -> {
                        if (f.type != 2) continue
                        val c = roadClass(cls, sub, tags) ?: continue
                        for (p in parts(2)) ways.add(OsmStore.makeWay(base + seq++, c, 0, "", p))
                    }
                    "transportation_name" -> {
                        if (f.type != 2 || cls !in NAMED_ROADS) continue
                        val nm = nameOf(tags)
                        if (nm.length < 2) continue
                        for (p in parts(2)) ways.add(OsmStore.makeWay(base + seq++, OsmStore.CLS_NAMELINE, 0, nm, p))
                    }
                    "building" -> if (f.type == 3) {
                        if (OsmStore.undergroundBuilding { tags[it]?.toString().orEmpty() }) continue
                        val h = (tags["render_height"] as? Number)?.toInt()?.coerceIn(0, 255) ?: 0
                        for (p in parts(4)) ways.add(OsmStore.makeWay(base + seq++, OsmStore.CLS_BUILDING, h, "", p))
                    }
                    "water" -> if (f.type == 3 && str(tags, "brunnel") != "tunnel") {
                        for (p in parts(4)) ways.add(OsmStore.makeWay(base + seq++, OsmStore.CLS_WATER, 0, "", p))
                    }
                    "waterway" -> if (f.type == 2 && str(tags, "brunnel") != "tunnel" && cls in WATERWAYS) {
                        for (p in parts(2)) ways.add(OsmStore.makeWay(base + seq++, OsmStore.CLS_STREAM, 0, "", p))
                    }
                    "landcover" -> if (f.type == 3 && cls in GREEN) {
                        val c = if (cls == "wood" || sub == "forest" || sub == "wood") OsmStore.CLS_WOOD else OsmStore.CLS_GRASS
                        for (p in parts(4)) ways.add(OsmStore.makeWay(base + seq++, c, 0, "", p))
                    }
                    "landuse" -> if (f.type == 3) {
                        val c = when (cls) {
                            "residential", "commercial", "retail" -> OsmStore.CLS_BLOCK
                            "pitch", "playground", "cemetery" -> OsmStore.CLS_GRASS
                            else -> null
                        } ?: continue
                        for (p in parts(4)) ways.add(OsmStore.makeWay(base + seq++, c, 0, "", p))
                    }
                    "park" -> {
                        val nm = nameOf(tags)
                        if (f.type == 3) {
                            val ps = parts(4)
                            for (p in ps) ways.add(OsmStore.makeWay(base + seq++, OsmStore.CLS_PARK, 0, "", p))
                            if (nm.length >= 2 && ps.isNotEmpty()) spots.add(centroidSpot(ps[0], nm))
                        } else if (f.type == 1 && nm.length >= 2) {
                            parts(1).firstOrNull()?.firstOrNull()?.let { spots.add(spot(Poi.LABEL, it, nm)) }
                        }
                    }
                    "place" -> if (f.type == 1 && cls in PLACES) {
                        val nm = nameOf(tags)
                        if (nm.length >= 2) parts(1).firstOrNull()?.firstOrNull()?.let { spots.add(spot(Poi.LABEL, it, nm)) }
                    }
                    "water_name" -> if (f.type == 1) {
                        val nm = nameOf(tags)
                        if (nm.length >= 2) parts(1).firstOrNull()?.firstOrNull()?.let { spots.add(spot(Poi.LABEL, it, nm)) }
                    }
                    "poi" -> if (f.type == 1) {
                        val type = poiType(cls, sub) ?: continue
                        var nm = OsmStore.cleanName(nameOf(tags))
                        if (type == Poi.SUBWAY && nm.isNotEmpty() && !nm.endsWith("站")) nm += "站"
                        parts(1).firstOrNull()?.firstOrNull()?.let { spots.add(spot(type, it, nm)) }
                    }
                }
            }
        }
        return Tile(key, ways, spots, System.currentTimeMillis())
    }

    private fun spot(type: Int, p: Pair<Double, Double>, name: String) =
        Spot(type, 0, Geo.e7(p.first), Geo.e7(p.second), name)

    private fun centroidSpot(ring: List<Pair<Double, Double>>, name: String): Spot {
        var sx = 0.0
        var sy = 0.0
        for (p in ring) {
            sx += p.first
            sy += p.second
        }
        return Spot(Poi.LABEL, 0, Geo.e7(sx / ring.size), Geo.e7(sy / ring.size), name)
    }

    private fun value(r: Reader): Any {
        var v: Any = ""
        while (r.more()) {
            val k = r.varint().toInt()
            v = when (k shr 3) {
                1 -> r.string()
                2 -> java.nio.ByteBuffer.wrap(r.b, r.p, 4).order(java.nio.ByteOrder.LITTLE_ENDIAN).float.also { r.p += 4 }
                3 -> java.nio.ByteBuffer.wrap(r.b, r.p, 8).order(java.nio.ByteOrder.LITTLE_ENDIAN).double.also { r.p += 8 }
                4, 5 -> r.varint()
                6 -> r.varint().let { (it ushr 1) xor -(it and 1) }
                7 -> r.varint() != 0L
                else -> {
                    r.skip(k and 7)
                    v
                }
            }
        }
        return v
    }

    private fun feature(r: Reader, keys: List<String>, values: List<Any>): Feature? {
        var tags = IntArray(0)
        var type = 0
        var geom = IntArray(0)
        while (r.more()) {
            val k = r.varint().toInt()
            when (k shr 3) {
                2 -> tags = r.packed()
                3 -> type = r.varint().toInt()
                4 -> geom = r.packed()
                else -> r.skip(k and 7)
            }
        }
        if (geom.isEmpty()) return null
        val map = HashMap<String, Any>()
        var i = 0
        while (i + 1 < tags.size) {
            val key = keys.getOrNull(tags[i])
            val v = values.getOrNull(tags[i + 1])
            if (key != null && v != null) map[key] = v
            i += 2
        }
        return Feature(map, type, geom)
    }

    /** 解出折线或外环，坐标是瓦片像素，x/y 交错；面只保留外环。 */
    private fun geometry(cmds: IntArray, type: Int): List<IntArray> {
        val parts = ArrayList<IntArray>()
        var cur = ArrayList<Int>()
        var x = 0
        var y = 0
        var i = 0
        fun flush() {
            if (cur.isNotEmpty()) parts.add(cur.toIntArray())
            cur = ArrayList()
        }
        while (i < cmds.size) {
            val c = cmds[i++]
            val id = c and 7
            val count = c ushr 3
            when (id) {
                1 -> repeat(count) {
                    if (i + 1 >= cmds.size) return parts
                    flush()
                    x += zz(cmds[i++])
                    y += zz(cmds[i++])
                    cur.add(x)
                    cur.add(y)
                    if (type == 1) flush()
                }
                2 -> repeat(count) {
                    if (i + 1 >= cmds.size) return parts
                    x += zz(cmds[i++])
                    y += zz(cmds[i++])
                    cur.add(x)
                    cur.add(y)
                }
                7 -> if (cur.size >= 2) {
                    cur.add(cur[0])
                    cur.add(cur[1])
                }
                else -> return parts
            }
        }
        flush()
        if (type != 3 || parts.isEmpty()) return parts
        val sign = area(parts[0]) >= 0
        return parts.filter { (area(it) >= 0) == sign }
    }

    private fun area(r: IntArray): Double {
        var a = 0.0
        var k = 0
        while (k + 3 < r.size) {
            a += r[k].toDouble() * r[k + 3] - r[k + 2].toDouble() * r[k + 1]
            k += 2
        }
        return a
    }

    private fun zz(v: Int) = (v ushr 1) xor -(v and 1)

    private fun str(tags: Map<String, Any>, key: String) = tags[key] as? String ?: ""

    private fun nameOf(tags: Map<String, Any>): String {
        for (k in listOf("name:zh", "name:zh-Hans", "name", "name:nonlatin")) {
            val v = str(tags, k).trim()
            if (v.isNotEmpty()) return v
        }
        return ""
    }

    private fun roadClass(cls: String, sub: String, tags: Map<String, Any>): Int? {
        if (str(tags, "brunnel") == "tunnel" && (cls == "rail" || cls == "transit")) return null
        return when (cls) {
            "motorway", "trunk" -> OsmStore.CLS_HIGHWAY
            "primary", "secondary" -> OsmStore.CLS_MAJOR
            "tertiary", "minor", "busway" -> OsmStore.CLS_STREET
            "service" -> if (str(tags, "service") in setOf("parking_aisle", "driveway")) null else OsmStore.CLS_MINOR
            "cycleway" -> OsmStore.CLS_CYCLE
            "track" -> if (str(tags, "bicycle") == "designated") OsmStore.CLS_CYCLE else OsmStore.CLS_PATH
            "path" -> when {
                sub == "cycleway" || str(tags, "bicycle") == "designated" -> OsmStore.CLS_CYCLE
                sub == "steps" || sub == "platform" -> null
                else -> OsmStore.CLS_PATH
            }
            "rail", "transit" -> if (sub in setOf("rail", "subway", "light_rail", "tram", "narrow_gauge", "monorail")) OsmStore.CLS_RAIL else null
            else -> null
        }
    }

    private fun poiType(cls: String, sub: String): Int? = when {
        sub == "bus_stop" -> Poi.BUS
        sub == "toilets" || cls == "toilets" -> Poi.TOILET
        sub == "supermarket" || sub == "mall" || sub == "department_store" -> Poi.MARKET
        sub == "convenience" -> Poi.STORE
        cls == "railway" && (sub == "station" || sub == "halt" || sub == "subway") -> Poi.SUBWAY
        sub == "hospital" -> Poi.HOSPITAL
        sub == "fuel" -> Poi.FUEL
        sub == "bicycle_rental" -> Poi.BIKE
        sub == "drinking_water" -> Poi.WATER
        sub == "school" || sub == "university" || sub == "college" -> Poi.SCHOOL
        sub == "parking" -> Poi.PARKING
        cls == "restaurant" || cls == "fast_food" || cls == "cafe" -> Poi.FOOD
        cls == "attraction" || sub == "viewpoint" || sub == "museum" -> Poi.SIGHT
        else -> null
    }

    private val LAYERS = setOf("transportation", "transportation_name", "building", "water", "waterway",
        "landcover", "landuse", "park", "place", "water_name", "poi")
    private val NAMED_ROADS = setOf("motorway", "trunk", "primary", "secondary", "tertiary", "minor")
    private val WATERWAYS = setOf("river", "stream", "canal", "ditch", "drain")
    private val GREEN = setOf("grass", "wood", "wetland")
    private val PLACES = setOf("suburb", "quarter", "neighbourhood", "village", "hamlet", "town")
}
