package com.bikehud.nav

import android.content.Intent
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.text.InputType
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import androidx.appcompat.widget.SwitchCompat

/** 码表显示设置（与码表双向同步）、地图内容、缓存和 Key。 */
class SettingsActivity : AppCompatActivity() {
    private lateinit var root: LinearLayout
    private lateinit var syncLine: TextView
    private lateinit var cacheLine: TextView
    private lateinit var fwLine: TextView
    private val refreshers = ArrayList<() -> Unit>()
    private var seenSeq = -1

    private val stateListener: () -> Unit = {
        renderSync()
        if (NavState.settingsSeq != seenSeq) {
            seenSeq = NavState.settingsSeq
            refreshers.forEach { it() }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        UiTheme.apply(this)
        super.onCreate(savedInstanceState)
        OsmStore.init(applicationContext)
        window.statusBarColor = BG
        androidx.core.view.WindowCompat.getInsetsController(window, window.decorView).isAppearanceLightStatusBars = !UiTheme.night(this)
        val scroll = ScrollView(this).apply { setBackgroundColor(BG) }
        root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(36), dp(16), dp(32))
        }
        scroll.addView(root)
        setContentView(scroll)

        val top = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        top.addView(text("‹", 30f, TEXT).apply {
            setPadding(0, 0, dp(14), dp(4))
            setOnClickListener { finish() }
        })
        top.addView(text("设置", 22f, TEXT, bold = true))
        root.addView(top)

        section("语音播报")
        val voice = card()
        sliderRow(voice, "码表音量", Board.VOICE, last = true)
        voice.addView(text("0 关闭，1 到 100 连续调节。码表设置里的音量按 10 一档。需要固件 2.3。", 12f, MUTED).apply {
            setPadding(0, dp(2), 0, dp(4))
        })

        section("码表显示")
        syncLine = text("", 12f, MUTED)
        root.addView(syncLine, lp(top = 0, bottom = 6))
        val board = card()
        segRow(board, "屏幕亮度", Board.BRIGHT, listOf("20" to 20, "40" to 40, "60" to 60, "80" to 80, "100" to 100))
        segRow(board, "配色（手机和码表）", Board.THEME, listOf("自动" to 0, "白天" to 1, "夜间" to 2))
        segRow(board, "地图视角", Board.VIEW, listOf("2.5D" to 1, "平面" to 0))
        segRow(board, "地图朝向", Board.ORIENT, listOf("车头朝上" to 0, "正北朝上" to 1))
        segRow(board, "默认缩放", Board.ZOOM, listOf("远" to 40, "中" to 64, "近" to 100, "很近" to 150))
        segRow(board, "走过的路线", Board.WALKED, listOf("变灰" to 0, "擦除" to 1))
        segRow(board, "位置预判", Board.LEAD, listOf("关" to 0, "0.3秒" to 3, "0.6秒" to 6))
        switchRow(board, "自动缩放", "随车速和转弯远近缩放", Board.AUTOZOOM)
        switchRow(board, "路程进度环", "屏幕边缘显示全程进度", Board.RING)
        switchRow(board, "清爽模式", "隐藏兴趣点和红绿灯提示，只看路", Board.CLEAN)
        switchRow(board, "显示地名", "路名、小区和公园名", Board.NAMES, last = true)

        section("地图内容")
        val content = card()
        localSwitch(content, "建筑物", "近处画出楼块轮廓", Prefs.buildings(this)) {
            Prefs.setBuildings(this, it)
            refreshMap()
        }
        localSwitch(content, "高德兴趣点", "超市、地铁站等用高德数据，更全更准", Prefs.amapPoi(this)) {
            Prefs.setAmapPoi(this, it)
            refreshMap()
        }
        content.addView(text("地图上显示", 14f, TEXT).apply { setPadding(0, dp(12), 0, dp(8)) })
        val grid = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        var line: LinearLayout? = null
        for ((i, type) in Poi.ALL.withIndex()) {
            if (i % 4 == 0) {
                line = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
                grid.addView(line, lp(bottom = 6))
            }
            val chip = text(Poi.title(type), 13f, TEXT).apply {
                gravity = Gravity.CENTER
                setPadding(dp(4), dp(8), dp(4), dp(8))
                maxLines = 1
            }
            fun paint() {
                val on = Prefs.poiEnabled(this, type)
                chip.background = pill(if (on) PRIMARY else CELL, if (on) 0 else STROKE)
                chip.setTextColor(if (on) ON_PRIMARY else MUTED)
            }
            paint()
            chip.setOnClickListener {
                Prefs.setPoiEnabled(this, type, !Prefs.poiEnabled(this, type))
                paint()
                refreshMap()
            }
            line!!.addView(chip, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = if (i % 4 == 3) 0 else dp(6)
            })
        }
        content.addView(grid)
        content.addView(text("地形来自 Mapzen Terrain Tiles（AWS），仅在码表倾斜视角显示。底图来自 OpenFreeMap 矢量瓦片（国内可直连）；红绿灯、电子眼、超市、地铁站来自高德，需要填写 Web 服务 Key 并打开「高德兴趣点」。", 12f, MUTED).apply {
            setPadding(0, dp(6), 0, 0)
        })

        section("离线缓存")
        val cache = card()
        cacheLine = text("", 14f, TEXT)
        cache.addView(cacheLine)
        cache.addView(text("走过的地方会缓存 30 天，再次经过时地图几乎立刻出现。", 12f, MUTED).apply {
            setPadding(0, dp(4), 0, dp(10))
        })
        cache.addView(button("清空缓存", false) {
            OsmStore.clear()
            renderCache()
            refreshMap()
            Toast.makeText(this, "已清空", Toast.LENGTH_SHORT).show()
        })
        renderCache()

        section("高德 Key")
        val keys = card()
        keys.addView(text("地图 Key（Android SDK，用来显示手机地图）", 12f, MUTED))
        val mapInput = input(Prefs.mapKey(this))
        keys.addView(mapInput, lp(top = 4, bottom = 10))
        keys.addView(text("Web 服务 Key（搜索、骑行规划、兴趣点）", 12f, MUTED))
        val webInput = input(Prefs.amapKey(this))
        keys.addView(webInput, lp(top = 4, bottom = 12))
        keys.addView(button("保存 Key", true) {
            Prefs.setMapKey(this, mapInput.text.toString())
            Prefs.setAmapKey(this, webInput.text.toString())
            Toast.makeText(this, "已保存", Toast.LENGTH_SHORT).show()
        })

        section("关于")
        val about = card()
        fwLine = text("", 14f, TEXT)
        about.addView(fwLine)
        about.addView(text("App ${appVersion()} · 协议 v3（需要配套的新固件）", 12f, MUTED).apply { setPadding(0, dp(4), 0, 0) })
        about.addView(text("码表按键：上/下 缩放，同时长按恢复；BOOT 短按切换地图/仪表，长按进入设置。", 12f, MUTED).apply {
            setPadding(0, dp(8), 0, 0)
        })
        renderSync()
    }

    override fun onResume() {
        super.onResume()
        NavState.listen(stateListener)
        refreshers.forEach { it() }
        renderSync()
    }

    override fun onPause() {
        NavState.unlisten(stateListener)
        super.onPause()
    }

    private fun renderSync() {
        val pending = Prefs.boardDirty(this).isNotEmpty()
        syncLine.text = when {
            NavState.connected && !pending -> "已与码表同步，码表上改的也会显示在这里"
            NavState.connected -> "正在同步到码表…"
            pending -> "码表未连接，连接后自动同步这些改动"
            else -> "码表未连接，显示的是上次同步的值"
        }
        fwLine.text = if (NavState.firmware.isNotBlank()) {
            "码表固件 v${NavState.firmware}" + if (NavState.battery >= 0) " · 电量 ${NavState.battery}%" else ""
        } else {
            "码表固件：连接后显示"
        }
    }

    private fun renderCache() {
        val (files, bytes) = OsmStore.cacheInfo()
        cacheLine.text = "已缓存 $files 块 · %.1f MB".format(bytes / 1048576.0)
    }

    private fun setBoard(key: Int, value: Int) {
        Prefs.setBoard(this, key, value, true)
        if (NavService.running) {
            startService(Intent(this, NavService::class.java).setAction(NavService.ACTION_SET)
                .putExtra(NavService.EXTRA_KEY, key).putExtra(NavService.EXTRA_VALUE, value))
        }
        renderSync()
        if (key == Board.THEME) UiTheme.apply(this)
    }

    private fun refreshMap() {
        if (NavService.running) startService(Intent(this, NavService::class.java).setAction(NavService.ACTION_REFRESH))
    }

    private fun sliderRow(parent: LinearLayout, title: String, key: Int, last: Boolean = false) {
        val value = text("0", 15f, TEXT, bold = true)
        val head = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(10), 0, 0)
        }
        head.addView(text(title, 15f, TEXT), LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        head.addView(value)
        val seek = SeekBar(this).apply {
            max = 100
            progress = Prefs.board(this@SettingsActivity, key).coerceIn(0, 100)
        }
        var tracking = false
        var lastSend = 0L
        fun paint() {
            if (tracking) return
            val cur = Prefs.board(this, key).coerceIn(0, 100)
            seek.progress = cur
            value.text = cur.toString()
        }
        seek.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar, progress: Int, fromUser: Boolean) {
                value.text = progress.toString()
                if (!fromUser) return
                val now = android.os.SystemClock.uptimeMillis()
                if (now - lastSend >= 120) {
                    lastSend = now
                    setBoard(key, progress)
                }
            }

            override fun onStartTrackingTouch(bar: SeekBar) {
                tracking = true
            }

            override fun onStopTrackingTouch(bar: SeekBar) {
                tracking = false
                lastSend = android.os.SystemClock.uptimeMillis()
                setBoard(key, bar.progress)
            }
        })
        refreshers.add(::paint)
        paint()
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, 0, 0, dp(6))
        }
        row.addView(head)
        row.addView(seek, lp(top = 4))
        parent.addView(row)
        if (!last) parent.addView(divider())
    }

    private fun segRow(parent: LinearLayout, title: String, key: Int, options: List<Pair<String, Int>>, last: Boolean = false) {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, dp(10), 0, dp(10))
        }
        row.addView(text(title, 15f, TEXT))
        val seg = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            background = pill(CELL, 0)
            setPadding(dp(3), dp(3), dp(3), dp(3))
        }
        val items = options.map { (label, value) ->
            text(label, 13f, TEXT).apply {
                gravity = Gravity.CENTER
                setPadding(0, dp(7), 0, dp(7))
                maxLines = 1
                setOnClickListener {
                    setBoard(key, value)
                    refreshers.forEach { r -> r() }
                }
            }.also { seg.addView(it, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)) } to value
        }
        fun paint() {
            val cur = Prefs.board(this, key)
            val best = options.minByOrNull { kotlin.math.abs(it.second - cur) }?.second
            for ((view, value) in items) {
                val on = value == best
                view.background = if (on) gradientPill() else null
                view.setTextColor(if (on) ON_PRIMARY else MUTED)
                view.typeface = if (on) Typeface.DEFAULT_BOLD else Typeface.DEFAULT
            }
        }
        refreshers.add(::paint)
        paint()
        row.addView(seg, lp(top = 8))
        parent.addView(row)
        if (!last) parent.addView(divider())
    }

    private fun switchRow(parent: LinearLayout, title: String, sub: String, key: Int, last: Boolean = false) {
        val sw = makeSwitch()
        var updating = false
        fun paint() {
            updating = true
            sw.isChecked = Prefs.board(this, key) != 0
            updating = false
        }
        sw.setOnCheckedChangeListener { _, on -> if (!updating) setBoard(key, if (on) 1 else 0) }
        refreshers.add(::paint)
        paint()
        parent.addView(switchLine(title, sub, sw))
        if (!last) parent.addView(divider())
    }

    private fun localSwitch(parent: LinearLayout, title: String, sub: String, value: Boolean, onChange: (Boolean) -> Unit) {
        val sw = makeSwitch()
        sw.isChecked = value
        sw.setOnCheckedChangeListener { _, on -> onChange(on) }
        parent.addView(switchLine(title, sub, sw))
        parent.addView(divider())
    }

    private fun switchLine(title: String, sub: String, sw: SwitchCompat): View {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(10), 0, dp(10))
        }
        val col = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        col.addView(text(title, 15f, TEXT))
        col.addView(text(sub, 12f, MUTED))
        row.addView(col, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(sw)
        row.setOnClickListener { sw.toggle() }
        return row
    }

    private fun makeSwitch() = SwitchCompat(this).apply {
        thumbTintList = ColorStateList(
            arrayOf(intArrayOf(android.R.attr.state_checked), intArrayOf()),
            intArrayOf(Color.WHITE, THUMB_OFF)
        )
        trackTintList = ColorStateList(
            arrayOf(intArrayOf(android.R.attr.state_checked), intArrayOf()),
            intArrayOf(PRIMARY, TRACK_OFF)
        )
    }

    private fun section(title: String) {
        root.addView(text(title, 13f, SECTION, bold = true), lp(top = 22, bottom = 8))
    }

    private fun card(): LinearLayout {
        val c = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = GradientDrawable().apply {
                setColor(CARD)
                cornerRadius = dp(16).toFloat()
            }
            setPadding(dp(16), dp(6), dp(16), dp(12))
        }
        root.addView(c)
        return c
    }

    private fun divider() = View(this).apply {
        setBackgroundColor(DIVIDER)
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 1)
    }

    private fun button(label: String, primary: Boolean, onClick: () -> Unit) = text(label, 15f, if (primary) ON_PRIMARY else TEXT, bold = primary).apply {
        gravity = Gravity.CENTER
        setPadding(0, dp(12), 0, dp(12))
        background = if (primary) gradientPill() else pill(CELL, STROKE)
        setOnClickListener { onClick() }
    }

    private fun input(value: String) = EditText(this).apply {
        setText(value)
        setTextColor(TEXT)
        textSize = 14f
        isSingleLine = true
        inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
        background = pill(CELL, STROKE)
        setPadding(dp(12), dp(10), dp(12), dp(10))
    }

    private fun text(s: String, size: Float, color: Int, bold: Boolean = false) = TextView(this).apply {
        text = s
        textSize = size
        setTextColor(color)
        if (bold) typeface = Typeface.DEFAULT_BOLD
    }

    private fun pill(color: Int, stroke: Int) = GradientDrawable().apply {
        setColor(color)
        cornerRadius = dp(12).toFloat()
        if (stroke != 0) setStroke(1, stroke)
    }

    private fun gradientPill() = GradientDrawable(
        GradientDrawable.Orientation.LEFT_RIGHT,
        intArrayOf(PRIMARY, PRIMARY_END)
    ).apply { cornerRadius = dp(10).toFloat() }

    private fun lp(top: Int = 0, bottom: Int = 0) = LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
    ).apply {
        topMargin = dp(top)
        bottomMargin = dp(bottom)
    }

    private fun appVersion(): String = try {
        packageManager.getPackageInfo(packageName, 0).versionName ?: ""
    } catch (_: Exception) {
        ""
    }

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    private fun res(id: Int) = androidx.core.content.ContextCompat.getColor(this, id)
    private val BG by lazy { res(R.color.bg) }
    private val CARD by lazy { res(R.color.card) }
    private val CELL by lazy { res(R.color.cell) }
    private val STROKE by lazy { res(R.color.stroke) }
    private val TEXT by lazy { res(R.color.text) }
    private val MUTED by lazy { res(R.color.muted) }
    private val PRIMARY by lazy { res(R.color.primary_start) }
    private val PRIMARY_END by lazy { res(R.color.primary_end) }
    private val ON_PRIMARY by lazy { res(R.color.on_primary) }
    private val SECTION by lazy { res(R.color.section) }
    private val DIVIDER by lazy { res(R.color.divider) }
    private val THUMB_OFF by lazy { res(R.color.switch_thumb_off) }
    private val TRACK_OFF by lazy { res(R.color.switch_track_off) }
}
