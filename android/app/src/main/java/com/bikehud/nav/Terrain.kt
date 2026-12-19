package com.bikehud.nav

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import java.io.File
import java.net.URL
import java.net.HttpURLConnection
import kotlin.math.*

/** Mapzen Terrarium tiles. Rows run south to north in the BLE grid, opposite to XYZ. */
internal class Terrain(val center: LatLng, val meters: ShortArray) {
    fun distance(point: LatLng) = Geo.haversine(center.lng, center.lat, point.lng, point.lat)

    companion object {
        const val SIDE = 49
        private const val STEP = 64
        private const val Z = 11
        private const val WORLD = 256 shl Z

        fun load(cache: File, center: LatLng): Terrain {
            val dir = File(cache, "terrain-z$Z").apply { mkdirs() }
            val tiles = HashMap<Pair<Int, Int>, Bitmap>()
            val heights = ShortArray(SIDE * SIDE)
            val eastScale = 111320.0 * cos(Math.toRadians(center.lat))
            fun sample(x: Int, y: Int): Double {
                val key = (x shr 8) to (y shr 8)
                val bmp = tiles.getOrPut(key) { tile(dir, key.first, key.second) }
                val rgb = bmp.getPixel(x and 255, y and 255)
                return (rgb and 0xffffff) / 256.0 - 32768.0
            }
            try {
                for (i in heights.indices) {
                    val e = (i % SIDE - SIDE / 2) * STEP
                    val n = (i / SIDE - SIDE / 2) * STEP
                    val w = Geo.gcjToWgs(center.lng + e / eastScale, center.lat + n / 110540.0)
                    val u = (w.lng + 180) / 360 * WORLD - 0.5
                    val v = (1 - asinh(tan(Math.toRadians(w.lat))) / PI) * WORLD / 2 - 0.5
                    val x = floor(u).toInt()
                    val y = floor(v).toInt()
                    fun row(j: Int) = sample(x, j) * (1 - (u - x)) + sample(x + 1, j) * (u - x)
                    val h = row(y) * (1 - (v - y)) + row(y + 1) * (v - y)
                    require(h in -600.0..9100.0)
                    heights[i] = h.roundToInt().toShort()
                }
                return Terrain(center, heights)
            } finally {
                tiles.values.forEach { it.recycle() }
                dir.listFiles()?.sortedByDescending { it.lastModified() }?.drop(48)?.forEach { it.delete() }
            }
        }

        private fun tile(dir: File, x: Int, y: Int): Bitmap {
            val file = File(dir, "${x}_$y.png")
            fun decode(bytes: ByteArray): Bitmap? {
                val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
                if (bounds.outWidth != 256 || bounds.outHeight != 256) return null
                return BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
            }
            if (file.isFile) decode(file.readBytes())?.let { return it }
            val con = URL("https://s3.amazonaws.com/elevation-tiles-prod/terrarium/$Z/$x/$y.png")
                .openConnection() as HttpURLConnection
            con.connectTimeout = 4000
            con.readTimeout = 6000
            try {
                check(con.responseCode == 200)
                val bytes = con.inputStream.use { it.readBytes() }
                val bmp = checkNotNull(decode(bytes))
                runCatching { file.writeBytes(bytes) }
                return bmp
            } finally {
                con.disconnect()
            }
        }
    }
}
