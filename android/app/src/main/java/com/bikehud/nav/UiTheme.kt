package com.bikehud.nav

import android.content.Context
import android.os.Handler
import android.os.Looper
import androidx.appcompat.app.AppCompatDelegate

/** 手机界面的白天/夜间，跟码表的「配色」设置一致：自动时按所在位置的日出日落。 */
object UiTheme {
    private const val FILE = "ui_theme"

    fun night(ctx: Context): Boolean = when (Prefs.board(ctx, Board.THEME)) {
        1 -> false
        2 -> true
        else -> {
            val p = ctx.getSharedPreferences(FILE, Context.MODE_PRIVATE)
            val lat = p.getFloat("lat", 35f).toDouble()
            val lng = p.getFloat("lng", 110f).toDouble()
            Sun.isNight(lat, lng)
        }
    }

    fun remember(ctx: Context, lat: Double, lng: Double) {
        ctx.getSharedPreferences(FILE, Context.MODE_PRIVATE).edit()
            .putFloat("lat", lat.toFloat()).putFloat("lng", lng.toFloat()).apply()
    }

    /** 模式变了会让已打开的界面自动重建。 */
    fun apply(ctx: Context) {
        val mode = if (night(ctx)) AppCompatDelegate.MODE_NIGHT_YES else AppCompatDelegate.MODE_NIGHT_NO
        if (AppCompatDelegate.getDefaultNightMode() != mode) AppCompatDelegate.setDefaultNightMode(mode)
    }

    fun applyLater(ctx: Context) {
        val app = ctx.applicationContext
        Handler(Looper.getMainLooper()).post { apply(app) }
    }
}
