package com.bikehud.nav

import kotlin.math.abs
import kotlin.math.asin
import kotlin.math.cos
import kotlin.math.ln
import kotlin.math.sin
import kotlin.math.sqrt

object Geo {
    fun haversine(lng1: Double, lat1: Double, lng2: Double, lat2: Double): Double {
        val r = 6371000.0
        val p1 = Math.toRadians(lat1)
        val p2 = Math.toRadians(lat2)
        val dp = Math.toRadians(lat2 - lat1)
        val dl = Math.toRadians(lng2 - lng1)
        val a = sin(dp / 2) * sin(dp / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2)
        return 2 * r * asin(sqrt(a.coerceIn(0.0, 1.0)))
    }

    /** 和固件 merc_x / merc_y 同一公式，zoom 与高德静态地图一致。 */
    fun mercX(lng: Double, zoom: Int): Double {
        val world = 256.0 * (1 shl zoom)
        return (lng + 180.0) / 360.0 * world
    }

    fun mercY(lat: Double, zoom: Int): Double {
        val world = 256.0 * (1 shl zoom)
        val s = sin(Math.toRadians(lat)).coerceIn(-0.9999, 0.9999)
        return (0.5 - ln((1 + s) / (1 - s)) / (4 * Math.PI)) * world
    }

    fun maneuverOf(action: String): Int {
        if (action.contains("掉头")) return 6
        if (action.contains("到达")) return 7
        if (action.contains("出发")) return 8
        if (action.contains("偏") && action.contains("左")) return 4
        if (action.contains("偏") && action.contains("右")) return 5
        if (action.contains("左")) return 2
        if (action.contains("右")) return 3
        if (action.contains("直行")) return 1
        return 1
    }

    fun e7(deg: Double): Int = (deg * 1e7).toInt()

    /** 手机 GPS 是 WGS-84，高德地图和静态图是 GCJ-02。 */
    fun wgsToGcj(lng: Double, lat: Double): LatLng {
        if (lng !in 72.004..137.8347 || lat !in 0.8293..55.8271) return LatLng(lng, lat)
        var dLat = transformLat(lng - 105.0, lat - 35.0)
        var dLng = transformLng(lng - 105.0, lat - 35.0)
        val rad = Math.toRadians(lat)
        var magic = sin(rad)
        magic = 1 - GCJ_EE * magic * magic
        val sqrtMagic = sqrt(magic)
        dLat = dLat * 180.0 / ((GCJ_A * (1 - GCJ_EE)) / (magic * sqrtMagic) * Math.PI)
        dLng = dLng * 180.0 / (GCJ_A / sqrtMagic * cos(rad) * Math.PI)
        return LatLng(lng + dLng, lat + dLat)
    }

    /** 路网数据是 WGS-84，查询前先从高德坐标换回去。 */
    fun gcjToWgs(lng: Double, lat: Double): LatLng {
        if (lng !in 72.004..137.8347 || lat !in 0.8293..55.8271) return LatLng(lng, lat)
        var wlng = lng
        var wlat = lat
        repeat(3) {
            val g = wgsToGcj(wlng, wlat)
            wlng -= g.lng - lng
            wlat -= g.lat - lat
        }
        return LatLng(wlng, wlat)
    }

    private const val GCJ_A = 6378245.0
    private const val GCJ_EE = 0.00669342162296594323

    private fun transformLat(x: Double, y: Double): Double {
        var r = -100.0 + 2.0 * x + 3.0 * y + 0.2 * y * y + 0.1 * x * y + 0.2 * sqrt(abs(x))
        r += (20.0 * sin(6.0 * x * Math.PI) + 20.0 * sin(2.0 * x * Math.PI)) * 2.0 / 3.0
        r += (20.0 * sin(y * Math.PI) + 40.0 * sin(y / 3.0 * Math.PI)) * 2.0 / 3.0
        r += (160.0 * sin(y / 12.0 * Math.PI) + 320.0 * sin(y * Math.PI / 30.0)) * 2.0 / 3.0
        return r
    }

    private fun transformLng(x: Double, y: Double): Double {
        var r = 300.0 + x + 2.0 * y + 0.1 * x * x + 0.1 * x * y + 0.1 * sqrt(abs(x))
        r += (20.0 * sin(6.0 * x * Math.PI) + 20.0 * sin(2.0 * x * Math.PI)) * 2.0 / 3.0
        r += (20.0 * sin(x * Math.PI) + 40.0 * sin(x / 3.0 * Math.PI)) * 2.0 / 3.0
        r += (150.0 * sin(x / 12.0 * Math.PI) + 300.0 * sin(x / 30.0 * Math.PI)) * 2.0 / 3.0
        return r
    }

    fun pixelShift(lng: Double, lat: Double, centerLng: Double, centerLat: Double, zoom: Int): Pair<Double, Double> {
        return abs(mercX(lng, zoom) - mercX(centerLng, zoom)) to abs(mercY(lat, zoom) - mercY(centerLat, zoom))
    }
}
