package com.bikehud.nav

import android.content.Context

object Prefs {
    private const val FILE = "bikehud"
    private const val AMAP_KEY = "amap_key"
    private const val MAP_KEY = "map_key"
    private const val PRIVACY = "privacy_ok"
    private const val DEV_MODE = "dev_mode"

    fun amapKey(context: Context): String = read(context, AMAP_KEY)

    fun setAmapKey(context: Context, key: String) = write(context, AMAP_KEY, key)

    fun mapKey(context: Context): String = read(context, MAP_KEY)

    fun setMapKey(context: Context, key: String) = write(context, MAP_KEY, key)

    fun privacyOk(context: Context): Boolean {
        return context.getSharedPreferences(FILE, Context.MODE_PRIVATE).getBoolean(PRIVACY, false)
    }

    fun setPrivacyOk(context: Context, ok: Boolean) {
        context.getSharedPreferences(FILE, Context.MODE_PRIVATE).edit().putBoolean(PRIVACY, ok).apply()
    }

    fun devMode(context: Context): Boolean {
        return context.getSharedPreferences(FILE, Context.MODE_PRIVATE).getBoolean(DEV_MODE, false)
    }

    fun setDevMode(context: Context, on: Boolean) {
        context.getSharedPreferences(FILE, Context.MODE_PRIVATE).edit().putBoolean(DEV_MODE, on).apply()
        DevLog.enabled = on
        DevLog.i("Prefs", if (on) "开发者模式已开启" else "开发者模式已关闭")
    }

    private fun read(context: Context, name: String): String {
        return context.getSharedPreferences(FILE, Context.MODE_PRIVATE)
            .getString(name, "")
            .orEmpty()
            .trim()
    }

    private fun write(context: Context, name: String, value: String) {
        context.getSharedPreferences(FILE, Context.MODE_PRIVATE)
            .edit()
            .putString(name, value.trim())
            .apply()
    }
}
