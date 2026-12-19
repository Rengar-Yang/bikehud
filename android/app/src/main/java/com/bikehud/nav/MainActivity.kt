package com.bikehud.nav

import android.Manifest
import android.annotation.SuppressLint
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.os.Build
import android.os.Bundle
import android.os.Looper
import android.view.View
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.lifecycle.Lifecycle
import com.amap.api.maps.AMap
import com.amap.api.maps.CameraUpdateFactory
import com.amap.api.maps.MapView
import com.amap.api.maps.MapsInitializer
import com.amap.api.maps.model.BitmapDescriptorFactory
import com.amap.api.maps.model.LatLng as GLatLng
import com.amap.api.maps.model.LatLngBounds
import com.amap.api.maps.model.Marker
import com.amap.api.maps.model.MarkerOptions
import com.amap.api.maps.model.Polyline
import com.amap.api.maps.model.PolylineOptions
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlin.math.roundToInt

class MainActivity : AppCompatActivity() {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main)
    private lateinit var search: EditText
    private lateinit var tipsBox: LinearLayout
    private lateinit var placeName: TextView
    private lateinit var meta: TextView
    private lateinit var status: TextView
    private lateinit var speedView: TextView
    private lateinit var locate: View
    private lateinit var card: View
    private var mapView: MapView? = null
    private var aMap: AMap? = null
    private var meMarker: Marker? = null
    private var destMarker: Marker? = null
    private var line: Polyline? = null
    private val routeLines = ArrayList<Polyline>()
    private var routeSig = ""
    private var myLoc: Location? = null
    private var myGcj: LatLng? = null
    private var destLng = Double.NaN
    private var destLat = Double.NaN
    private var destName = ""
    private data class Stop(val lng: Double, val lat: Double, val name: String)
    private val stops = ArrayList<Stop>()
    private val viaMarkers = ArrayList<Marker>()
    private val viaIcons = HashMap<Int, Bitmap>()
    // null = destination, -1 = new waypoint, otherwise the waypoint being replaced.
    private var viaIndex: Int? = null
    private val addingVia get() = viaIndex != null
    private var expanded = true
    private lateinit var tipsScroll: android.widget.ScrollView
    private lateinit var clearSearch: TextView
    private var navKickAt = 0L
    private lateinit var addVia: TextView
    private lateinit var stopsRow: LinearLayout
    private var follow = true
    private var centered = false
    private var riding = false
    private var suppressSearch = false
    private var searchJob: Job? = null
    private var previewJob: Job? = null
    private var activeRoute: RideRoute? = null
    private var listening = false
    private var mapState: Bundle? = null
    private var bootMapKey = ""

    private val ask = registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { granted ->
        if (granted.values.all { it }) startLocation()
        else meta.text = "需要定位、蓝牙和通知权限"
    }

    private var night = false

    override fun onCreate(savedInstanceState: Bundle?) {
        UiTheme.apply(this)
        super.onCreate(savedInstanceState)
        night = UiTheme.night(this)
        androidx.core.view.WindowCompat.getInsetsController(window, window.decorView).isAppearanceLightStatusBars = !night
        mapState = savedInstanceState
        setContentView(R.layout.activity_main)
        search = findViewById(R.id.search)
        tipsBox = findViewById(R.id.tips)
        tipsScroll = findViewById(R.id.tipsScroll)
        clearSearch = findViewById(R.id.clearSearch)
        placeName = findViewById(R.id.placeName)
        meta = findViewById(R.id.meta)
        status = findViewById(R.id.status)
        speedView = findViewById(R.id.speed)
        locate = findViewById(R.id.locate)
        card = findViewById(R.id.card)
        addVia = findViewById(R.id.addVia)
        stopsRow = findViewById(R.id.stopsRow)
        status.text = NavService.statusText
        addVia.setOnClickListener { editVia(if (addingVia) null else -1) }
        findViewById<View>(R.id.clearVia).setOnClickListener {
            confirm("清空所有途经点？", "保留终点并重新规划路线", "清空") { removeStop(0, true) }
        }
        findViewById<View>(R.id.origin).setOnClickListener {
            expanded = !expanded
            refreshStops()
        }
        clearSearch.setOnClickListener {
            when {
                addingVia -> editVia(null)
                stops.isNotEmpty() && search.text.toString() == destName -> confirmEnd()
                else -> search.text.clear()
            }
        }
        search.setOnEditorActionListener { _, action, _ ->
            if (action != android.view.inputmethod.EditorInfo.IME_ACTION_SEARCH) false
            else {
                hideKeyboard()
                scheduleSearch()
                true
            }
        }
        riding = NavService.running && (Prefs.navActive(this) || NavService.simulating)
        expanded = !riding
        if (riding || savedInstanceState?.getBoolean("planning") == true) {
            restoreStops()
        } else Prefs.setTrip(this, "", "", false)
        refreshStops()
        findViewById<View>(R.id.settings).setOnClickListener { showKeys() }
        findViewById<View>(R.id.settings).setOnLongClickListener {
            askDevMode()
            true
        }
        applyDevMode()
        findViewById<View>(R.id.chip).setOnClickListener { connectBoard() }
        findViewById<View>(R.id.weather).setOnClickListener { showWeather() }
        findViewById<View>(R.id.start).setOnClickListener {
            if (addingVia) {
                hideKeyboard()
                hideTips()
                meta.text = "点地图选择途经点，或点顶部取消"
            } else if (riding) {
                if (!follow) recenter() else activeRoute?.let {
                    follow = false
                    updateStartButton()
                    fit(it.points)
                } ?: recenter()
            } else if (stops.isEmpty()) {
                search.requestFocus()
                getSystemService(InputMethodManager::class.java).showSoftInput(search, 0)
            } else startNav()
        }
        findViewById<View>(R.id.simulate).setOnClickListener { startSim() }
        findViewById<View>(R.id.stop).setOnClickListener { confirmEnd() }
        locate.setOnClickListener { recenter() }
        val rateLabel = findViewById<TextView>(R.id.rateLabel)
        val rateBar = findViewById<SeekBar>(R.id.rateBar)
        fun applyRate(progress: Int) {
            val rate = 1.0 + progress / 10.0
            NavService.simRate = rate
            rateLabel.text = "模拟 %.1f×".format(rate)
        }
        rateBar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(seekBar: SeekBar?, progress: Int, fromUser: Boolean) = applyRate(progress)
            override fun onStartTrackingTouch(seekBar: SeekBar?) {}
            override fun onStopTrackingTouch(seekBar: SeekBar?) {}
        })
        applyRate(rateBar.progress)
        search.addTextChangedListener(object : android.text.TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: android.text.Editable?) {
                if (suppressSearch) return
                updateClear()
                scheduleSearch()
            }
        })
        onBackPressedDispatcher.addCallback(this, object : androidx.activity.OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                when {
                    addingVia || search.hasFocus() || tipsScroll.visibility == View.VISIBLE ||
                        search.text.toString() != destName -> editVia(null)
                    expanded && stops.size > 1 -> {
                        expanded = false
                        refreshStops()
                    }
                    else -> {
                        isEnabled = false
                        try { onBackPressedDispatcher.onBackPressed() } finally { isEnabled = true }
                    }
                }
            }
        })
        card.post { placeLocate() }
        /* 底部卡片高度会随导航、调试信息变化，定位按钮和高德标志要跟着挪 */
        card.addOnLayoutChangeListener { _, _, top, _, bottom, _, oldTop, _, oldBottom ->
            if (bottom - top != oldBottom - oldTop) card.post { placeLocate() }
        }
        if (Prefs.privacyOk(this)) bootMap() else askPrivacy()
    }

    private fun askPrivacy() {
        AlertDialog.Builder(this)
            .setTitle("使用高德地图")
            .setMessage("地图、搜索和骑行路线由高德提供。同意后才会加载地图。")
            .setCancelable(false)
            .setPositiveButton("同意") { _, _ ->
                Prefs.setPrivacyOk(this, true)
                bootMap()
            }
            .setNegativeButton("退出") { _, _ -> finish() }
            .show()
    }

    private fun bootMap() {
        MapsInitializer.updatePrivacyShow(this, true, true)
        MapsInitializer.updatePrivacyAgree(this, true)
        val key = Prefs.mapKey(this)
        bootMapKey = key
        if (key.isNotEmpty()) MapsInitializer.setApiKey(key)
        val holder = findViewById<FrameLayout>(R.id.mapHolder)
        val view = MapView(this)
        holder.addView(view, FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.MATCH_PARENT
        ))
        view.onCreate(mapState)
        mapView = view
        if (lifecycle.currentState.isAtLeast(Lifecycle.State.RESUMED)) view.onResume()
        val map = view.map
        aMap = map
        map.mapType = if (night) AMap.MAP_TYPE_NIGHT else AMap.MAP_TYPE_NORMAL
        map.uiSettings.apply {
            isZoomControlsEnabled = false
            isCompassEnabled = false
            isScaleControlsEnabled = true
            isMyLocationButtonEnabled = false
        }
        map.setOnMapClickListener { point ->
            pickDestination(point.longitude, point.latitude, null)
        }
        map.setOnMapLongClickListener { point ->
            pickDestination(point.longitude, point.latitude, null)
        }
        map.setOnPOIClickListener { poi ->
            val at = poi.coordinate
            pickDestination(at.longitude, at.latitude, poi.name)
        }
        card.post { placeLocate() }
        if (key.isEmpty()) meta.text = "点右上角填写地图 Key 后才能看到地图"
        redrawStopMarkers()
        if (ensurePerms()) startLocation()
    }

    private fun scheduleSearch() {
        searchJob?.cancel()
        tipsScroll.visibility = View.GONE
        val word = search.text.toString().trim()
        if (word.length < 1) {
            tipsScroll.visibility = View.GONE
            return
        }
        searchJob = scope.launch {
            kotlinx.coroutines.delay(320)
            val key = Prefs.amapKey(this@MainActivity)
            if (key.isBlank()) {
                meta.text = "点右上角填写 Web 服务 Key 后才能搜索"
                return@launch
            }
            val near = myGcj
            val result = withContext(Dispatchers.IO) { runCatching { Amap.tips(key, word, near) } }
            if (search.text.toString().trim() != word) return@launch
            result.onSuccess { showTips(it) }
                .onFailure { meta.text = it.message ?: "搜索失败" }
        }
    }

    private fun showTips(places: List<Amap.Place>) {
        tipsBox.removeAllViews()
        if (places.isEmpty()) {
            meta.text = "没有找到地点，试试街道名或附近地标"
            tipsScroll.visibility = View.GONE
            return
        }
        tipsScroll.visibility = View.VISIBLE
        tipsScroll.scrollTo(0, 0)
        tipsScroll.layoutParams = tipsScroll.layoutParams.apply {
            height = minOf(dp(220), dp(68) * places.size, resources.displayMetrics.heightPixels / 3)
        }
        for (place in places) {
            val row = layoutInflater.inflate(R.layout.item_tip, tipsBox, false)
            row.findViewById<TextView>(R.id.tipName).text = place.name
            row.findViewById<TextView>(R.id.tipDetail).text = place.detail
            row.setOnClickListener {
                hideTips()
                hideKeyboard()
                setDestination(place.lng, place.lat, place.name)
            }
            tipsBox.addView(row)
        }
    }

    private fun destChain() = stops.joinToString(";") { "${it.lng},${it.lat}" }

    private fun nameChain() = stops.joinToString("|") { java.net.URLEncoder.encode(it.name, "UTF-8") }

    private fun saveStops() {
        Prefs.setTrip(this, destChain(), nameChain(), Prefs.navActive(this))
    }

    private fun syncDest() {
        val last = stops.lastOrNull()
        if (last == null) {
            destLng = Double.NaN
            destLat = Double.NaN
            destName = ""
            placeName.text = "搜索或点选目的地"
            return
        }
        destLng = last.lng
        destLat = last.lat
        destName = last.name
        placeName.text = if (stops.size > 1) "${last.name} · ${stops.size - 1} 个途经点" else last.name
    }

    private fun restoreStops() {
        val chain = Prefs.destChain(this)
        if (chain.isBlank()) return
        stops.clear()
        val names = Prefs.destNames(this).split("|")
        chain.split(";").forEachIndexed { i, raw ->
            val p = raw.split(",")
            if (p.size != 2) return@forEachIndexed
            val lng = p[0].toDoubleOrNull() ?: return@forEachIndexed
            val lat = p[1].toDoubleOrNull() ?: return@forEachIndexed
            val decoded = names.getOrNull(i)?.let {
                runCatching { java.net.URLDecoder.decode(it, "UTF-8") }.getOrDefault(it)
            }.orEmpty()
            stops.add(Stop(lng, lat, decoded.ifBlank { "地点 ${i + 1}" }))
        }
        if (stops.isEmpty()) return
        syncDest()
        refreshStops()
    }

    private fun confirm(title: String, detail: String, action: String, run: () -> Unit) {
        AlertDialog.Builder(this).setTitle(title).setMessage(detail)
            .setNegativeButton("取消", null).setPositiveButton(action) { _, _ -> run() }.show()
    }

    private fun confirmEnd() {
        if (riding) {
            confirm("结束本次导航？", "将停止码表导航并清空本次路线。", "结束导航") { stopNav() }
        } else if (stops.isNotEmpty()) {
            confirm("清空路线？", "将移除终点和所有途经点。", "清空") { removeStop(stops.lastIndex) }
        }
    }

    private fun updateClear() {
        clearSearch.visibility = if (addingVia || search.text.isNotEmpty()) View.VISIBLE else View.GONE
        val clearRoute = stops.isNotEmpty() && search.text.toString() == destName
        clearSearch.contentDescription = when {
            addingVia -> "取消编辑途经点"
            clearRoute && riding -> "结束导航"
            clearRoute -> "清空路线"
            else -> "清除搜索"
        }
    }

    private fun setQuery(text: String) {
        suppressSearch = true
        search.setText(text)
        search.setSelection(text.length)
        suppressSearch = false
        updateClear()
    }

    private fun editVia(index: Int?) {
        hideTips()
        viaIndex = index
        expanded = index == null && !riding
        if (index == null) {
            hideKeyboard()
            if (meta.text.startsWith("点地图选择途经点")) meta.text = "已取消编辑"
        }
        setQuery(index?.let { stops.getOrNull(it)?.name.orEmpty() } ?: destName)
        refreshStops()
        if (index != null) {
            search.requestFocus()
            search.selectAll()
            search.post { getSystemService(InputMethodManager::class.java).showSoftInput(search, 0) }
        }
    }

    private fun refreshStops() {
        val count = (stops.size - 1).coerceAtLeast(0)
        val origin = findViewById<TextView>(R.id.origin)
        findViewById<View>(R.id.originRow).visibility = if (stops.isEmpty()) View.GONE else View.VISIBLE
        origin.text = when {
            addingVia -> "终点 · $destName"
            count == 0 -> "●  我的位置"
            expanded -> "●  我的位置  ▴"
            else -> "●  我的位置 · ${count}途经  ▾"
        }
        origin.setSingleLine()
        origin.ellipsize = android.text.TextUtils.TruncateAt.END
        origin.isEnabled = count > 0 && !addingVia
        origin.contentDescription = if (count == 0 || addingVia) origin.text else
            if (expanded) "收起途经点" else "展开 $count 个途经点"
        findViewById<View>(R.id.clearVia).visibility =
            if (count > 1 && expanded && !addingVia) View.VISIBLE else View.GONE
        addVia.text = if (addingVia) "取消" else "＋ 途经点"
        addVia.visibility = if (count >= 8 && !addingVia) View.GONE else View.VISIBLE
        val index = viaIndex
        findViewById<TextView>(R.id.searchRole).text = when {
            index == null -> "终"
            index < 0 -> "途经${count + 1}"
            else -> "途经${index + 1}"
        }
        search.hint = if (addingVia) "搜索或点地图选途经点" else "想骑去哪里？"
        if (!addingVia && !search.hasFocus() && search.text.toString() != destName) setQuery(destName)
        updateClear()
        val scroll = findViewById<android.widget.ScrollView>(R.id.viaScroll)
        scroll.visibility = if (expanded && count > 0) View.VISIBLE else View.GONE
        scroll.layoutParams = scroll.layoutParams.apply { height = dp(46 * minOf(count, 3)) }
        stopsRow.removeAllViews()
        if (expanded) for (i in 0 until count) {
            val row = LinearLayout(this).apply { gravity = android.view.Gravity.CENTER_VERTICAL }
            fun cell(label: String, description: String, width: Int, weight: Float = 0f, action: () -> Unit) {
                row.addView(TextView(this).apply {
                    text = label
                    contentDescription = description
                    setSingleLine()
                    ellipsize = android.text.TextUtils.TruncateAt.END
                    gravity = if (weight > 0) android.view.Gravity.CENTER_VERTICAL else android.view.Gravity.CENTER
                    textSize = if (weight > 0) 15f else 20f
                    setTextColor(ContextCompat.getColor(context, if (weight > 0) R.color.text else R.color.text2))
                    setOnClickListener { action() }
                }, LinearLayout.LayoutParams(dp(width), dp(46), weight))
            }
            val name = stops[i].name
            cell("  ${i + 1}   $name", "修改途经点${i + 1} $name", 0, 1f) { editVia(i) }
            if (i > 0) cell("↑", "上移$name", 44) { moveVia(i, i - 1) }
            if (i + 1 < count) cell("↓", "下移$name", 44) { moveVia(i, i + 1) }
            cell("×", "删除$name", 46) { removeStop(i) }
            stopsRow.addView(row)
        }
        updateStartButton()
        findViewById<View>(R.id.stop).visibility = if (riding) View.VISIBLE else View.GONE
        findViewById<View>(R.id.simulate).visibility = if (devMode && !riding && !addingVia) View.VISIBLE else View.GONE
    }

    private fun updateStartButton() {
        findViewById<TextView>(R.id.start).apply {
            text = when {
                addingVia -> "地图选点"
                riding && !follow -> "返回跟随"
                riding -> "路线全览"
                stops.isEmpty() -> "选择终点"
                else -> "开始导航"
            }
        }
    }

    private fun moveVia(from: Int, to: Int) {
        java.util.Collections.swap(stops, from, to)
        commitStops()
    }

    private fun removeStop(index: Int, allVia: Boolean = false) {
        if (index !in stops.indices) return
        viaIndex = null
        previewJob?.cancel()
        when {
            allVia -> stops.subList(0, stops.lastIndex).clear()
            index == stops.lastIndex -> stops.clear()
            else -> stops.removeAt(index)
        }
        commitStops()
    }

    private fun commitStops() {
        hideTips()
        hideKeyboard()
        viaIndex = null
        previewJob?.cancel()
        syncDest()
        saveStops()
        redrawStopMarkers()
        refreshStops()
        if (stops.isEmpty()) {
            clearRouteLine()
            activeRoute = null
            meta.text = "搜索地点，或在地图上点选终点"
            if (riding) stopNav()
        } else if (riding) {
            if (NavService.simulating) startSim() else startNav()
        } else {
            previewRoute()
        }
    }

    private fun redrawStopMarkers() {
        val map = aMap ?: return
        viaMarkers.forEach { it.remove() }
        viaMarkers.clear()
        if (stops.isEmpty()) {
            destMarker?.remove()
            destMarker = null
            return
        }
        val last = stops.last()
        val pos = GLatLng(last.lat, last.lng)
        val marker = destMarker
        if (marker == null) {
            destMarker = map.addMarker(MarkerOptions().position(pos).title(last.name).zIndex(3f))
        } else {
            marker.position = pos
            marker.title = last.name
        }
        for (i in 0 until stops.lastIndex) {
            val s = stops[i]
            val pin = map.addMarker(
                MarkerOptions()
                    .position(GLatLng(s.lat, s.lng))
                    .title(s.name)
                    .icon(BitmapDescriptorFactory.fromBitmap(viaIcon(i + 1)))
                    .anchor(0.5f, 0.5f)
                    .zIndex(3f)
            )
            if (pin != null) viaMarkers.add(pin)
        }
    }

    private fun viaIcon(n: Int): Bitmap {
        return viaIcons.getOrPut(n) {
            val size = dp(28)
            val bitmap = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888)
            val canvas = Canvas(bitmap)
            val paint = Paint(Paint.ANTI_ALIAS_FLAG)
            paint.color = Color.parseColor("#E36A12")
            canvas.drawCircle(size / 2f, size / 2f, size / 2f - 1f, paint)
            paint.color = Color.WHITE
            paint.textAlign = Paint.Align.CENTER
            paint.textSize = size * 0.48f
            val y = size / 2f - (paint.descent() + paint.ascent()) / 2f
            canvas.drawText(n.toString(), size / 2f, y, paint)
            bitmap
        }
    }

    private var lastPickAt = 0L
    private var lastViaPick: LatLng? = null

    private fun pickDestination(lng: Double, lat: Double, name: String?) {
        if (riding && !addingVia) {
            if (search.hasFocus() || tipsScroll.visibility == View.VISIBLE) editVia(null)
            return
        }
        val now = android.os.SystemClock.elapsedRealtime()
        val via = lastViaPick
        if (!addingVia && via != null && now - lastPickAt < 400 &&
            Geo.haversine(lng, lat, via.lng, via.lat) < 35) return
        lastViaPick = if (addingVia) LatLng(lng, lat) else null
        val near = !addingVia && !destLng.isNaN() && Geo.haversine(lng, lat, destLng, destLat) < 35
        if (near && now - lastPickAt < 400) {
            if (!name.isNullOrBlank() && stops.isNotEmpty()) {
                stops[stops.lastIndex] = stops.last().copy(name = name)
                syncDest()
                saveStops()
                redrawStopMarkers()
                refreshStops()
            }
            return
        }
        lastPickAt = now
        follow = false
        hideTips()
        hideKeyboard()
        val title = if (name.isNullOrBlank()) "地图选点" else name
        setDestination(lng, lat, title)
        if (name.isNullOrBlank() && stops.any { it.lng == lng && it.lat == lat && it.name == "地图选点" }) resolveName(lng, lat)
    }

    private fun setDestination(lng: Double, lat: Double, name: String) {
        val stop = Stop(lng, lat, name)
        val index = viaIndex
        val at = when (index) {
            null, -1 -> stops.lastIndex
            else -> index
        }
        val next = if (index == -1) at else at + 1
        if (listOfNotNull(stops.getOrNull(at - 1), stops.getOrNull(next)).any {
                Geo.haversine(lng, lat, it.lng, it.lat) < 5.0
            }) {
            meta.text = "和相邻地点太近，请换个位置"
            return
        }
        when {
            index != null && index >= 0 -> stops[index] = stop
            index != null && stops.isNotEmpty() && stops.size < 9 -> stops.add(stops.lastIndex, stop)
            stops.isEmpty() -> stops.add(stop)
            else -> stops[stops.lastIndex] = stop
        }
        expanded = !riding
        commitStops()
        if (index == -1) findViewById<android.widget.ScrollView>(R.id.viaScroll).apply {
            post { fullScroll(View.FOCUS_DOWN) }
        }
    }

    private fun resolveName(lng: Double, lat: Double) {
        val key = Prefs.amapKey(this)
        if (key.isBlank()) return
        scope.launch {
            val name = withContext(Dispatchers.IO) {
                runCatching { Amap.placeName(key, lng, lat) }.getOrDefault("地图选点")
            }
            val idx = stops.indexOfLast { it.lng == lng && it.lat == lat }
            if (idx < 0 || stops[idx].name != "地图选点") return@launch
            stops[idx] = stops[idx].copy(name = name)
            syncDest()
            saveStops()
            redrawStopMarkers()
            refreshStops()
        }
    }

    private fun previewRoute() {
        val me = myGcj
        if (me == null || stops.isEmpty()) {
            meta.text = "正在定位，定位后显示骑行路线"
            return
        }
        val key = Prefs.amapKey(this)
        if (key.isBlank()) {
            meta.text = "点右上角填写 Web 服务 Key 后才能规划路线"
            return
        }
        meta.text = if (stops.size > 1) "正在规划，含 ${stops.size - 1} 个途经点" else "正在规划骑行路线"
        val chain = destChain()
        val pts = stops.map { LatLng(it.lng, it.lat) }
        previewJob?.cancel()
        previewJob = scope.launch {
            val result = withContext(Dispatchers.IO) {
                runCatching {
                    val route = Amap.bicycleThrough(key, me, pts)
                    route.grade = Grade.load(route)
                    route
                }
            }
            if (chain != destChain()) return@launch
            result.onSuccess { route ->
                activeRoute = route
                refreshRouteLine(true)
                val km = route.distanceM / 1000.0
                val min = (route.durationSec / 60.0).roundToInt().coerceAtLeast(1)
                val profile = route.grade
                val via = if (stops.size > 1) " · ${stops.size - 1} 个途经点" else ""
                meta.text = if (profile != null) {
                    "%.1f 公里 · 约 %d 分钟%s\n爬升 %d 米 · 下降 %d 米".format(km, min, via, profile.ascentM, profile.descentM)
                } else {
                    "%.1f 公里 · 骑行约 %d 分钟%s".format(km, min, via)
                }
            }.onFailure {
                clearRouteLine()
                meta.text = it.message ?: "规划失败"
            }
        }
    }

    private fun refreshRouteLine(fitCamera: Boolean) {
        val route = activeRoute ?: return
        val me = myGcj
        val along = if (me == null) 0.0 else route.progress(me.lng, me.lat).along
        drawRoute(route, along)
        if (fitCamera) fit(route.ribbons(along).flatMap { it.points }.ifEmpty { route.points })
    }

    private fun clearRouteLine() {
        line?.remove()
        line = null
        routeLines.forEach { it.remove() }
        routeLines.clear()
        routeSig = ""
    }

    /** 平路用原来的路线色，上坡橙色，下坡绿色。 */
    private fun drawRoute(route: RideRoute, along: Double) {
        val map = aMap ?: return
        val ribbons = route.ribbons(along)
        if (ribbons.isEmpty()) return
        val sig = ribbons.joinToString(",") { it.kind.toString() }
        val flat = ContextCompat.getColor(this, R.color.route)
        val up = Color.parseColor("#E36A12")
        val down = Color.parseColor("#1C9A62")
        if (sig != routeSig || routeLines.size != ribbons.size) {
            clearRouteLine()
            routeSig = sig
            for (rb in ribbons) {
                val opts = rb.points.map { GLatLng(it.lat, it.lng) }
                if (opts.size < 2) continue
                val color = when (rb.kind) {
                    Grade.UP -> up
                    Grade.DOWN -> down
                    else -> flat
                }
                routeLines.add(map.addPolyline(PolylineOptions().addAll(opts).width(16f).color(color).zIndex(2f)))
            }
            return
        }
        for (i in ribbons.indices) {
            if (i >= routeLines.size) break
            routeLines[i].points = ribbons[i].points.map { GLatLng(it.lat, it.lng) }
        }
    }

    private fun fit(points: List<LatLng>) {
        val map = aMap ?: return
        if (points.isEmpty()) return
        val bounds = LatLngBounds.builder()
        points.forEach { bounds.include(GLatLng(it.lat, it.lng)) }
        myGcj?.let { bounds.include(GLatLng(it.lat, it.lng)) }
        map.animateCamera(
            CameraUpdateFactory.newLatLngBoundsRect(
                bounds.build(),
                dp(40),
                dp(40),
                minOf(findViewById<View>(R.id.topPanel).height + dp(56), resources.displayMetrics.heightPixels / 3),
                minOf(card.height + dp(24), resources.displayMetrics.heightPixels / 2)
            )
        )
    }

    @SuppressLint("MissingPermission")
    private fun startLocation() {
        if (listening) return
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION) != PackageManager.PERMISSION_GRANTED) return
        val lm = getSystemService(LocationManager::class.java)
        if (lm.isProviderEnabled(LocationManager.GPS_PROVIDER)) {
            lm.requestLocationUpdates(LocationManager.GPS_PROVIDER, 500L, 0f, locationListener, Looper.getMainLooper())
        }
        if (lm.isProviderEnabled(LocationManager.NETWORK_PROVIDER)) {
            lm.requestLocationUpdates(LocationManager.NETWORK_PROVIDER, 2000L, 0f, locationListener, Looper.getMainLooper())
        }
        val last = lm.getLastKnownLocation(LocationManager.GPS_PROVIDER)
            ?: lm.getLastKnownLocation(LocationManager.NETWORK_PROVIDER)
        if (last != null) locationListener.onLocationChanged(last)
        listening = true
    }

    private val locationListener = LocationListener { loc ->
        if (loc.latitude == 0.0 && loc.longitude == 0.0) return@LocationListener
        if (NavService.simulating) return@LocationListener
        val prev = myLoc
        if (prev != null && loc.provider != LocationManager.GPS_PROVIDER && prev.provider == LocationManager.GPS_PROVIDER) {
            val age = android.os.SystemClock.elapsedRealtimeNanos() - prev.elapsedRealtimeNanos
            if (age in 0..20_000_000_000L) return@LocationListener
        }
        val first = myGcj == null
        myLoc = loc
        myGcj = Geo.wgsToGcj(loc.longitude, loc.latitude)
        if (loc.provider == LocationManager.GPS_PROVIDER && loc.hasSpeed() && loc.speed >= 0f) {
            speedView.text = "%.1f".format(loc.speed * 3.6)
        }
        val map = aMap ?: return@LocationListener
        val fix = myGcj ?: return@LocationListener
        val pos = GLatLng(fix.lat, fix.lng)
        val marker = meMarker
        if (marker == null) {
            meMarker = map.addMarker(
                MarkerOptions().position(pos).anchor(0.5f, 0.5f).icon(BitmapDescriptorFactory.fromBitmap(dot())).zIndex(4f)
            )
        } else {
            marker.position = pos
        }
        if (!centered) {
            map.moveCamera(CameraUpdateFactory.newLatLngZoom(pos, 16f))
            centered = true
        } else if (follow && riding) {
            map.moveCamera(CameraUpdateFactory.newLatLng(pos))
        }
        if (first && !riding && !destLng.isNaN() && activeRoute == null) previewRoute()
        refreshWeather(false)
        refreshRouteLine(false)
    }

    private fun recenter() {
        follow = true
        updateStartButton()
        if (NavService.simulating) {
            meMarker?.position?.let { aMap?.animateCamera(CameraUpdateFactory.newLatLngZoom(it, 16f)) }
            return
        }
        val loc = myGcj ?: run {
            meta.text = "正在定位，请检查手机定位服务"
            return
        }
        aMap?.animateCamera(CameraUpdateFactory.newLatLngZoom(GLatLng(loc.lat, loc.lng), 16f))
    }

    private fun startNav() {
        hideTips()
        if (Prefs.amapKey(this).isBlank()) {
            meta.text = "请先填写 Web 服务 Key"
            showKeys()
            return
        }
        if (destLng.isNaN()) {
            meta.text = "先搜索或在地图上点一个目的地"
            return
        }
        if (!ensurePerms()) return
        previewJob?.cancel()
        riding = true
        expanded = false
        viaIndex = null
        hideKeyboard()
        follow = true
        refreshStops()
        meta.text = "正在导航，定位发往码表"
        val intent = Intent(this, NavService::class.java).setAction(NavService.ACTION_NAV)
        saveStops()
        Prefs.setNavActive(this, true)
        intent.putExtra(NavService.EXTRA_DEST, destChain())
        intent.putExtra(NavService.EXTRA_NAME, destName)
        ContextCompat.startForegroundService(this, intent)
    }

    private fun startSim() {
        if (!devMode) return
        hideTips()
        if (Prefs.amapKey(this).isBlank()) {
            meta.text = "请先填写 Web 服务 Key"
            showKeys()
            return
        }
        if (destLng.isNaN()) {
            meta.text = "先搜索或在地图上点一个目的地"
            return
        }
        if (myGcj == null) {
            meta.text = "还没有定位，模拟需要当前位置当起点"
            return
        }
        if (!ensurePerms()) return
        previewJob?.cancel()
        riding = true
        expanded = false
        viaIndex = null
        hideKeyboard()
        follow = true
        refreshStops()
        meta.text = "模拟全程，拖动滑条可以改速度"
        (findViewById<View>(R.id.simulate) as TextView).text = "模拟中"
        val intent = Intent(this, NavService::class.java).setAction(NavService.ACTION_SIM)
        Prefs.setNavActive(this, false)
        saveStops()
        intent.putExtra(NavService.EXTRA_DEST, destChain())
        intent.putExtra(NavService.EXTRA_NAME, destName)
        ContextCompat.startForegroundService(this, intent)
    }

    private fun connectBoard() {
        if (!ensurePerms()) return
        ContextCompat.startForegroundService(
            this,
            Intent(this, NavService::class.java).setAction(NavService.ACTION_CONNECT)
        )
    }

    private fun stopNav() {
        riding = false
        expanded = true
        hideTips()
        hideKeyboard()
        viaIndex = null
        previewJob?.cancel()
        stops.clear()
        syncDest()
        refreshStops()
        redrawStopMarkers()
        clearRouteLine()
        activeRoute = null
        meta.text = "搜索或点选目的地"
        Prefs.setTrip(this, "", "", false)
        (findViewById<View>(R.id.simulate) as TextView).text = "模拟全程"
        startService(Intent(this, NavService::class.java).setAction(NavService.ACTION_STOP))
        status.text = "已结束"
    }

    private var weatherAskAt = 0L

    private fun refreshWeather(force: Boolean) {
        val at = myGcj ?: return
        val now = android.os.SystemClock.elapsedRealtime()
        if (!force && now - weatherAskAt < 30_000) return
        weatherAskAt = now
        val key = Prefs.amapKey(this)
        scope.launch(Dispatchers.IO) { Weather.refresh(at.lat, at.lng, key, force) }
    }

    private fun showWeather() {
        val f = NavState.weather ?: return
        AlertDialog.Builder(this)
            .setTitle("天气预报")
            .setMessage(Weather.detail(f))
            .setPositiveButton("好", null)
            .setNeutralButton("刷新") { _, _ -> refreshWeather(true) }
            .show()
    }

    private fun showKeys() {
        startActivity(Intent(this, SettingsActivity::class.java))
    }

    private val stateListener: () -> Unit = { renderState() }

    private fun renderState() {
        val s = NavState
        val wx = findViewById<TextView>(R.id.weather)
        val f = s.weather
        if (f != null) {
            wx.text = "${f.short()} · ${f.outlook()}"
            wx.visibility = View.VISIBLE
        } else {
            wx.visibility = View.GONE
        }
        val wxErr = Weather.error().let { if (it.isNotBlank()) "天气：$it" else "" }
        val lines = if (devMode) listOf(s.bleText, s.navText, s.tilesText, wxErr) else listOf(s.navText.ifBlank { s.bleText })
        status.text = lines.filter { it.isNotBlank() }.joinToString("\n")
        val chipText = findViewById<TextView>(R.id.chipText)
        val dot = findViewById<View>(R.id.chipDot)
        chipText.text = when {
            !s.connected -> if (NavService.running) "码表连接中…" else "点此连接码表"
            s.battery >= 0 -> "码表 ${s.battery}%" + if (s.charging) " ⚡" else ""
            else -> "码表已连接"
        }
        dot.backgroundTintList = android.content.res.ColorStateList.valueOf(
            Color.parseColor(if (s.connected) "#3DDC84" else if (NavService.running) "#FFB020" else "#6B7280")
        )
        val bar = findViewById<android.widget.ProgressBar>(R.id.mapBar)
        when {
            s.mapPct >= 0 -> {
                bar.visibility = View.VISIBLE
                bar.progress = s.mapPct
            }
            s.dlPct >= 0 && NavService.running -> {
                bar.visibility = View.VISIBLE
                bar.progress = s.dlPct.coerceAtLeast(3)
            }
            else -> bar.visibility = View.GONE
        }
        val info = findViewById<TextView>(R.id.mapInfo)
        info.text = s.mapText
        info.visibility = if (devMode && s.mapText.isNotBlank() && NavService.running) View.VISIBLE else View.GONE
        val row = findViewById<View>(R.id.navRow)
        row.visibility = if (s.hasRoute && NavService.running) View.VISIBLE else View.GONE
        if (s.hasRoute) {
            findViewById<TextView>(R.id.turnArrow).text = arrowOf(s.maneuver)
            findViewById<TextView>(R.id.turnDist).text = distText(s.distTurn)
            val slope = when {
                s.gradePct in -40..-3 -> "下坡 ${-s.gradePct}%"
                s.gradePct in 3..40 -> "上坡 ${s.gradePct}%"
                s.aheadKind == 1 && s.aheadDist in 0..800 -> "前方上坡 ${distText(s.aheadDist)}"
                s.aheadKind == 2 && s.aheadDist in 0..800 -> "前方下坡 ${distText(s.aheadDist)}"
                else -> ""
            }
            findViewById<TextView>(R.id.turnRoad).text = listOf(slope, s.road).filter { it.isNotBlank() }.joinToString(" · ")
            findViewById<TextView>(R.id.remainText).text = distText(s.remain)
            findViewById<TextView>(R.id.etaText).text = if (s.etaMin > 0) "约 ${s.etaMin} 分钟" else "剩余"
            findViewById<TextView>(R.id.lightText).text = if (s.lightDist >= 0) distText(s.lightDist) else "--"
            findViewById<TextView>(R.id.lightSub).text = if (s.lightDist >= 0) "红绿灯 · 共${s.lightsLeft}" else "红绿灯"
            findViewById<TextView>(R.id.limitText).text = if (s.limit > 0) "${s.limit}" else "--"
            findViewById<TextView>(R.id.limitSub).text = if (s.camDist >= 0) "摄像头 ${distText(s.camDist)}" else "限速"
        }
        if (NavService.running && !NavService.simulating && s.speed > 0) speedView.text = "%.1f".format(s.speed)
    }

    private fun arrowOf(m: Int) = when (m) {
        2 -> "↰"
        3 -> "↱"
        4 -> "↖"
        5 -> "↗"
        6 -> "↶"
        7 -> "⚑"
        else -> "↑"
    }

    private fun distText(m: Int) = if (m >= 1000) "%.1fkm".format(m / 1000.0) else "${m}m"

    private fun hideTips() {
        searchJob?.cancel()
        tipsScroll.visibility = View.GONE
    }

    private fun hideKeyboard() {
        val imm = getSystemService(InputMethodManager::class.java)
        imm.hideSoftInputFromWindow(search.windowToken, 0)
        search.clearFocus()
    }

    private fun placeLocate() {
        val lp = locate.layoutParams as FrameLayout.LayoutParams
        if (lp.bottomMargin != card.height + dp(16)) {
            lp.bottomMargin = card.height + dp(16)
            locate.layoutParams = lp
        }
        aMap?.uiSettings?.setLogoBottomMargin(card.height + dp(8))
    }

    private var devMode = false

    /** 长按设置按钮，输入密码进出开发者模式；开发者模式才显示下载、传输等调试信息。 */
    private fun askDevMode() {
        if (devMode) {
            AlertDialog.Builder(this)
                .setTitle("开发者模式")
                .setMessage("退出开发者模式，隐藏调试信息？")
                .setPositiveButton("退出") { _, _ -> setDev(false) }
                .setNegativeButton("取消", null)
                .show()
            return
        }
        val input = EditText(this).apply {
            inputType = android.text.InputType.TYPE_CLASS_NUMBER or android.text.InputType.TYPE_NUMBER_VARIATION_PASSWORD
            hint = "密码"
        }
        val box = FrameLayout(this).apply {
            setPadding(dp(20), dp(8), dp(20), 0)
            addView(input)
        }
        AlertDialog.Builder(this)
            .setTitle("进入开发者模式")
            .setView(box)
            .setPositiveButton("确定") { _, _ ->
                if (input.text.toString() == "0614") setDev(true)
                else android.widget.Toast.makeText(this, "密码不对", android.widget.Toast.LENGTH_SHORT).show()
            }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun setDev(on: Boolean) {
        Prefs.setDevMode(this, on)
        applyDevMode()
        android.widget.Toast.makeText(this, if (on) "已进入开发者模式" else "已退出开发者模式", android.widget.Toast.LENGTH_SHORT).show()
        renderState()
    }

    private fun applyDevMode() {
        devMode = Prefs.devMode(this)
        val visibility = if (devMode) View.VISIBLE else View.GONE
        findViewById<View>(R.id.simulate).visibility = if (riding) View.GONE else visibility
        findViewById<View>(R.id.rateControls).visibility = visibility
        if (!devMode && NavService.simulating) stopNav()
        if (devMode) {
            status.maxLines = 6
            status.ellipsize = null
            status.movementMethod = android.text.method.ScrollingMovementMethod()
        } else {
            status.movementMethod = null
            status.maxLines = 1
            status.ellipsize = android.text.TextUtils.TruncateAt.END
            status.scrollTo(0, 0)
        }
    }

    private fun ensurePerms(): Boolean {
        val missing = needed().filter {
            ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED
        }
        if (missing.isEmpty()) return true
        ask.launch(missing.toTypedArray())
        return false
    }

    private fun needed(): List<String> {
        val list = mutableListOf(
            Manifest.permission.ACCESS_FINE_LOCATION,
            Manifest.permission.ACCESS_COARSE_LOCATION
        )
        if (Build.VERSION.SDK_INT >= 31) {
            list += Manifest.permission.BLUETOOTH_SCAN
            list += Manifest.permission.BLUETOOTH_CONNECT
        }
        if (Build.VERSION.SDK_INT >= 33) list += Manifest.permission.POST_NOTIFICATIONS
        return list
    }

    private fun dot(): Bitmap {
        val size = dp(28)
        val bitmap = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(bitmap)
        val paint = Paint(Paint.ANTI_ALIAS_FLAG)
        paint.color = Color.WHITE
        canvas.drawCircle(size / 2f, size / 2f, size / 2f - 1f, paint)
        paint.color = Color.parseColor("#2F6BFF")
        canvas.drawCircle(size / 2f, size / 2f, size / 3.4f, paint)
        return bitmap
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

    override fun onResume() {
        super.onResume()
        UiTheme.apply(this)
        if (mapView != null && Prefs.mapKey(this) != bootMapKey) {
            recreate()
            return
        }
        mapView?.onResume()
        NavState.listen(stateListener)
        renderState()
        NavService.currentRide?.let { ride ->
            activeRoute = ride
            refreshRouteLine(false)
        }
        if (Prefs.navActive(this) && !NavService.running && stops.isNotEmpty() &&
            android.os.SystemClock.elapsedRealtime() - navKickAt > 4000
        ) {
            navKickAt = android.os.SystemClock.elapsedRealtime()
            startNav()
        }
        fun syncRemainingStops() {
            if (!riding || destChain() == Prefs.destChain(this)) return
            val oldSize = stops.size
            restoreStops()
            val index = viaIndex
            if (index != null && index >= 0) {
                val updated = index - (oldSize - stops.size)
                if (updated < 0) editVia(null) else viaIndex = updated
            }
            redrawStopMarkers()
            refreshStops()
        }
        NavService.stopsListener = { syncRemainingStops() }
        syncRemainingStops()
        NavService.routeListener = { ride ->
            if (riding) {
                activeRoute = ride
                refreshRouteLine(false)
            }
        }
        NavService.simListener = sim@{ point, spd ->
            speedView.text = "%.0f".format(spd)
            val map = aMap ?: return@sim
            val pos = GLatLng(point.lat, point.lng)
            val marker = meMarker
            if (marker == null) {
                meMarker = map.addMarker(
                    MarkerOptions().position(pos).anchor(0.5f, 0.5f).icon(BitmapDescriptorFactory.fromBitmap(dot())).zIndex(4f)
                )
            } else {
                marker.position = pos
            }
            if (follow) map.moveCamera(CameraUpdateFactory.newLatLng(pos))
            activeRoute?.let { drawRoute(it, it.progress(point.lng, point.lat).along) }
        }
    }

    override fun onPause() {
        NavState.unlisten(stateListener)
        NavService.stopsListener = null
        NavService.routeListener = null
        NavService.simListener = null
        mapView?.onPause()
        super.onPause()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        outState.putBoolean("planning", !riding && stops.isNotEmpty())
        super.onSaveInstanceState(outState)
        mapView?.onSaveInstanceState(outState)
    }

    override fun onDestroy() {
        searchJob?.cancel()
        previewJob?.cancel()
        scope.cancel()
        if (listening) {
            getSystemService(LocationManager::class.java).removeUpdates(locationListener)
        }
        mapView?.onDestroy()
        super.onDestroy()
    }
}
