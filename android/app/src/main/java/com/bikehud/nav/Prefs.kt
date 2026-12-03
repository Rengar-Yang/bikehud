package com.bikehud.nav

import android.content.Context
import android.content.SharedPreferences

object Prefs {
    private const val FILE = "bikehud"
    private const val AMAP_KEY = "amap_key"
    private const val MAP_KEY = "map_key"
    private const val PRIVACY = "privacy_ok"
    private const val BOARD_ADDR = "board_addr"
    private const val BOARD_DIRTY = "board_dirty"
    private const val POI_OFF = "poi_off"
    private const val BUILDINGS = "buildings"
    private const val AMAP_POI = "amap_poi"
    private const val DEV_MODE = "dev_mode"
    private const val DEST = "dest_chain"
    private const val DEST_NAMES = "dest_names"
    private const val NAV_ON = "nav_on"

    fun amapKey(context: Context): String = read(context, AMAP_KEY)

    fun setAmapKey(context: Context, key: String) = write(context, AMAP_KEY, key)

    fun mapKey(context: Context): String = read(context, MAP_KEY)

    fun setMapKey(context: Context, key: String) = write(context, MAP_KEY, key)

    fun privacyOk(context: Context): Boolean = sp(context).getBoolean(PRIVACY, false)

    fun setPrivacyOk(context: Context, ok: Boolean) {
        sp(context).edit().putBoolean(PRIVACY, ok).apply()
    }

    fun boardAddress(context: Context): String = read(context, BOARD_ADDR)

    fun setBoardAddress(context: Context, addr: String) {
        if (addr.isNotBlank()) write(context, BOARD_ADDR, addr)
    }

    /** 码表上的显示设置；以码表回报为准，离线时改动先记成待同步。 */
    fun board(context: Context, key: Int): Int = sp(context).getInt("board_$key", Board.default(key))

    fun boardAll(context: Context): Map<Int, Int> = Board.KEYS.associateWith { board(context, it) }

    fun setBoard(context: Context, key: Int, value: Int, dirty: Boolean) {
        val prefs = sp(context)
        val set = prefs.getStringSet(BOARD_DIRTY, emptySet()).orEmpty().toMutableSet()
        if (dirty) set.add(key.toString()) else set.remove(key.toString())
        prefs.edit().putInt("board_$key", value).putStringSet(BOARD_DIRTY, set).apply()
    }

    fun boardDirty(context: Context): Map<Int, Int> {
        val set = sp(context).getStringSet(BOARD_DIRTY, emptySet()).orEmpty()
        return set.mapNotNull { it.toIntOrNull() }.associateWith { board(context, it) }
    }

    fun clearBoardDirty(context: Context) {
        sp(context).edit().remove(BOARD_DIRTY).apply()
    }

    fun poiEnabled(context: Context, type: Int): Boolean {
        val off = sp(context).getStringSet(POI_OFF, null) ?: Poi.DEFAULT_OFF.map { it.toString() }.toSet()
        return type.toString() !in off
    }

    fun poiMask(context: Context): Set<Int> = Poi.ALL.filter { poiEnabled(context, it) }.toSet()

    fun setPoiEnabled(context: Context, type: Int, on: Boolean) {
        val prefs = sp(context)
        val off = (prefs.getStringSet(POI_OFF, null) ?: Poi.DEFAULT_OFF.map { it.toString() }.toSet()).toMutableSet()
        if (on) off.remove(type.toString()) else off.add(type.toString())
        prefs.edit().putStringSet(POI_OFF, off).apply()
    }

    fun buildings(context: Context): Boolean = sp(context).getBoolean(BUILDINGS, true)

    fun setBuildings(context: Context, on: Boolean) = sp(context).edit().putBoolean(BUILDINGS, on).apply()

    fun amapPoi(context: Context): Boolean = sp(context).getBoolean(AMAP_POI, true)

    fun setAmapPoi(context: Context, on: Boolean) = sp(context).edit().putBoolean(AMAP_POI, on).apply()

    fun devMode(context: Context): Boolean = sp(context).getBoolean(DEV_MODE, false)

    fun setDevMode(context: Context, on: Boolean) = sp(context).edit().putBoolean(DEV_MODE, on).apply()

    fun destChain(context: Context): String = read(context, DEST)

    fun destNames(context: Context): String = read(context, DEST_NAMES)

    fun navActive(context: Context): Boolean = sp(context).getBoolean(NAV_ON, false)

    fun setNavActive(context: Context, on: Boolean) = sp(context).edit().putBoolean(NAV_ON, on).apply()

    /** chain 是 lng,lat;lng,lat，names 是 URL 编码后用 | 隔开。 */
    fun setTrip(context: Context, chain: String, names: String, active: Boolean) {
        sp(context).edit()
            .putString(DEST, chain.trim())
            .putString(DEST_NAMES, names.trim())
            .putBoolean(NAV_ON, active)
            .apply()
    }

    private fun sp(context: Context): SharedPreferences = context.getSharedPreferences(FILE, Context.MODE_PRIVATE)

    private fun read(context: Context, name: String): String {
        return sp(context).getString(name, "").orEmpty().trim()
    }

    private fun write(context: Context, name: String, value: String) {
        sp(context).edit().putString(name, value.trim()).apply()
    }
}

/** 和固件 settings.h 的键、默认值、范围一致。 */
object Board {
    const val BRIGHT = 1
    const val THEME = 2
    const val ORIENT = 3
    const val AUTOZOOM = 4
    const val RING = 5
    const val CLEAN = 6
    const val WALKED = 7
    const val LEAD = 8
    const val ZOOM = 9
    const val NAMES = 10
    const val VIEW = 11
    const val VOICE = 12
    val KEYS = (1..12).toList()
    private val DEFAULT = intArrayOf(0, 80, 0, 0, 1, 1, 0, 0, 3, 64, 1, 1, 70)
    private val MIN = intArrayOf(0, 10, 0, 0, 0, 0, 0, 0, 0, 24, 0, 0, 0)
    private val MAX = intArrayOf(0, 100, 2, 1, 1, 1, 1, 1, 6, 192, 1, 1, 100)

    fun default(key: Int) = DEFAULT.getOrElse(key) { 0 }
    fun clamp(key: Int, v: Int) = v.coerceIn(MIN.getOrElse(key) { 0 }, MAX.getOrElse(key) { 255 })
}

/** 和固件 board.h 的 POI_* 一致。 */
object Poi {
    const val LIGHT = 1
    const val CAMERA = 2
    const val LIMIT = 3
    const val SUBWAY = 4
    const val BUS = 5
    const val MARKET = 6
    const val STORE = 7
    const val TOILET = 8
    const val FUEL = 9
    const val HOSPITAL = 10
    const val BIKE = 11
    const val WATER = 12
    const val FOOD = 13
    const val SIGHT = 14
    const val SCHOOL = 15
    const val PARKING = 16
    const val LABEL = 0
    val ALL = (1..16).toList()
    val DEFAULT_OFF = setOf(BUS, FOOD, PARKING, FUEL)

    fun title(type: Int) = when (type) {
        LIGHT -> "红绿灯"
        CAMERA -> "摄像头"
        LIMIT -> "限速牌"
        SUBWAY -> "地铁站"
        BUS -> "公交站"
        MARKET -> "超市商场"
        STORE -> "便利店"
        TOILET -> "厕所"
        FUEL -> "加油站"
        HOSPITAL -> "医院"
        BIKE -> "共享单车点"
        WATER -> "饮水点"
        FOOD -> "餐饮"
        SIGHT -> "景点"
        SCHOOL -> "学校"
        PARKING -> "停车场"
        else -> "地名"
    }

    /** 数值越小越先上图。 */
    fun rank(type: Int) = when (type) {
        LIGHT -> 0
        CAMERA -> 1
        LIMIT -> 2
        SUBWAY -> 3
        HOSPITAL -> 4
        MARKET -> 5
        TOILET -> 6
        STORE -> 7
        WATER -> 8
        BIKE -> 9
        FUEL -> 10
        SIGHT -> 11
        SCHOOL -> 12
        BUS -> 13
        PARKING -> 14
        else -> 15
    }
}
