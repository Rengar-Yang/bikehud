package com.bikehud.nav

import android.util.Log
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.CopyOnWriteArrayList

/** 开发者模式环形日志，同时打到 logcat。 */
object DevLog {
    data class Line(val t: Long, val level: String, val tag: String, val msg: String)

    private const val MAX = 800
    private val lines = ArrayList<Line>(MAX)
    private val lock = Any()
    private val fmt = SimpleDateFormat("HH:mm:ss.SSS", Locale.US)
    @Volatile var enabled = true
    private val listeners = CopyOnWriteArrayList<(Line) -> Unit>()

    fun d(tag: String, msg: String) = add("D", tag, msg)
    fun i(tag: String, msg: String) = add("I", tag, msg)
    fun w(tag: String, msg: String) = add("W", tag, msg)
    fun e(tag: String, msg: String) = add("E", tag, msg)

    fun e(tag: String, msg: String, err: Throwable?) {
        add("E", tag, if (err == null) msg else "$msg | ${err.javaClass.simpleName}: ${err.message}")
        if (err != null) Log.e("BikeHud/$tag", msg, err)
    }

    private fun add(level: String, tag: String, msg: String) {
        if (!enabled) return
        val line = Line(System.currentTimeMillis(), level, tag, msg)
        synchronized(lock) {
            if (lines.size >= MAX) lines.removeAt(0)
            lines.add(line)
        }
        when (level) {
            "E" -> Log.e("BikeHud/$tag", msg)
            "W" -> Log.w("BikeHud/$tag", msg)
            "I" -> Log.i("BikeHud/$tag", msg)
            else -> Log.d("BikeHud/$tag", msg)
        }
        listeners.forEach { runCatching { it(line) } }
    }

    fun snapshot(): String {
        val copy: List<Line>
        synchronized(lock) { copy = ArrayList(lines) }
        if (copy.isEmpty()) return "(暂无日志)"
        return copy.joinToString("\n") { l ->
            "${fmt.format(Date(l.t))} ${l.level}/${l.tag}: ${l.msg}"
        }
    }

    fun clear() {
        synchronized(lock) { lines.clear() }
        i("Dev", "日志已清空")
    }

    fun addListener(listener: (Line) -> Unit) {
        listeners.add(listener)
    }

    fun removeListener(listener: (Line) -> Unit) {
        listeners.remove(listener)
    }
}
