package com.bikehud.nav

import android.annotation.SuppressLint
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Intent
import android.content.pm.ServiceInfo
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.os.Build
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.os.SystemClock
import androidx.core.app.NotificationCompat
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlin.math.roundToInt

class NavService : Service() {
    private val scope = CoroutineScope(Dispatchers.Default + SupervisorJob())
    private lateinit var ble: BleLink
    private var loop: Job? = null
    private var mapJob: Job? = null
    private var routeJob: Job? = null
    private var wake: PowerManager.WakeLock? = null
    private var listening = false

    @Volatile private var destText = ""
    @Volatile private var lastLoc: Location? = null
    @Volatile private var speedKmh = 0.0
    @Volatile private var bearing = 0.0
    @Volatile private var route: RideRoute? = null
    @Volatile private var routeEpoch = 0
    @Volatile private var simAlong = 0.0
    @Volatile private var simPoint: LatLng? = null
    private var simPosted = -1
    private var mapEpoch = -1
    private var mapLat = 0.0
    private var mapLng = 0.0
    private var mapAt = 0L
    private var mapRetryAt = 0L
    private var replanAt = 0L
    private var prevLoc: Location? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        ble = BleLink(applicationContext, ::postBle)
        startInForeground("准备导航")
        val pm = getSystemService(PowerManager::class.java)
        wake = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "bikehud:nav").apply { acquire() }
        ensureLoop()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                simulating = false
                simPoint = null
                stopSelf()
                return START_NOT_STICKY
            }
            ACTION_CONNECT -> connect()
            ACTION_NAV, ACTION_SIM -> {
                destText = intent.getStringExtra(EXTRA_DEST)?.trim().orEmpty()
                val name = intent.getStringExtra(EXTRA_NAME)?.trim().orEmpty()
                simulating = intent.action == ACTION_SIM
                simAlong = 0.0
                simPoint = null
                simPosted = -1
                route = null
                routeEpoch++
                connect()
                listenLocation()
                post(when {
                    simulating -> "模拟全程：正在规划 $name"
                    destText.isEmpty() -> "已开始，只显示速度"
                    name.isNotEmpty() -> "正在规划：$name"
                    else -> "正在规划"
                })
            }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        loop?.cancel()
        mapJob?.cancel()
        routeJob?.cancel()
        ble.disconnect()
        simulating = false
        simPoint = null
        if (listening) {
            val lm = getSystemService(LocationManager::class.java)
            lm.removeUpdates(locationListener)
        }
        if (wake?.isHeld == true) wake?.release()
        super.onDestroy()
    }

    private fun connect() {
        if (ble.ready.get()) return
        scope.launch {
            try {
                ble.connect()
            } catch (e: Exception) {
                postBle(e.message ?: "蓝牙连接失败")
            }
        }
    }

    @SuppressLint("MissingPermission")
    private fun listenLocation() {
        if (listening) return
        val lm = getSystemService(LocationManager::class.java)
        if (lm.isProviderEnabled(LocationManager.GPS_PROVIDER)) {
            lm.requestLocationUpdates(LocationManager.GPS_PROVIDER, 500L, 0f, locationListener, Looper.getMainLooper())
        }
        if (lm.isProviderEnabled(LocationManager.NETWORK_PROVIDER)) {
            lm.requestLocationUpdates(LocationManager.NETWORK_PROVIDER, 2000L, 0f, locationListener, Looper.getMainLooper())
        }
        val seeded = listOf(LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER)
            .mapNotNull { runCatching { lm.getLastKnownLocation(it) }.getOrNull() }
            .filter { it.latitude != 0.0 || it.longitude != 0.0 }
            .minByOrNull { if (it.hasAccuracy()) it.accuracy else 10000f }
        if (seeded != null) locationListener.onLocationChanged(seeded)
        listening = true
    }

    private val locationListener = LocationListener { loc ->
        if (loc.latitude == 0.0 && loc.longitude == 0.0) return@LocationListener
        val prev = prevLoc
        if (prev != null && loc.provider != LocationManager.GPS_PROVIDER && prev.provider == LocationManager.GPS_PROVIDER) {
            val age = android.os.SystemClock.elapsedRealtimeNanos() - prev.elapsedRealtimeNanos
            if (age in 0..20_000_000_000L) return@LocationListener
        }
        if (loc.hasSpeed() && loc.speed >= 0f && loc.provider == LocationManager.GPS_PROVIDER) {
            speedKmh = loc.speed * 3.6
        } else if (prev != null) {
            val dt = (loc.time - prev.time) / 1000.0
            if (dt in 0.4..30.0) {
                val meters = Geo.haversine(prev.longitude, prev.latitude, loc.longitude, loc.latitude)
                speedKmh = meters / dt * 3.6
            }
        }
        if (loc.hasBearing() && loc.provider == LocationManager.GPS_PROVIDER && (!loc.hasSpeed() || loc.speed > 0.8f)) {
            bearing = loc.bearing.toDouble()
        }
        prevLoc = loc
        lastLoc = loc
    }

    private fun gcj(loc: Location) = Geo.wgsToGcj(loc.longitude, loc.latitude)

    private fun ensureLoop() {
        if (loop != null) return
        loop = scope.launch {
            while (isActive) {
                try {
                    tick()
                } catch (e: Exception) {
                    post(e.message ?: "导航中断")
                }
                delay(250)
            }
        }
    }

    private fun tick() {
        val loc = lastLoc
        if (simulating && route != null) {
            advanceSim()
        } else if (loc != null) {
            maybeRoute(loc)
        }
        val here = simPoint ?: loc?.let { gcj(it) } ?: return
        if (ble.ready.get() && ble.mtu >= 64) sendNav(here, loc)
        maybeMap(here)
    }

    private fun advanceSim() {
        val ride = route ?: return
        val meters = 22.0 * simRate.coerceIn(1.0, 32.0) / 3.6 * 0.25
        if (simAlong < ride.distanceM) {
            simAlong = (simAlong + meters).coerceAtMost(ride.distanceM)
        }
        val (point, heading) = ride.pose(simAlong)
        simPoint = point
        speedKmh = if (simAlong >= ride.distanceM - 1) 0.0 else 22.0 * simRate.coerceIn(1.0, 32.0)
        bearing = heading
        val pct = if (ride.distanceM <= 1) 100 else (simAlong / ride.distanceM * 100).toInt().coerceIn(0, 100)
        if (pct / 5 != simPosted) {
            simPosted = pct / 5
            post(if (pct >= 100) "模拟完成，已到达终点" else "模拟全程 $pct%")
        }
        val main = android.os.Handler(Looper.getMainLooper())
        main.post { simListener?.invoke(point, speedKmh) }
    }

    private fun maybeRoute(loc: Location) {
        val dest = destText
        if (dest.isEmpty() || routeJob?.isActive == true) return
        val here = gcj(loc)
        val current = route
        val off = current?.progress(here.lng, here.lat)?.offRouteM ?: Double.MAX_VALUE
        val now = SystemClock.elapsedRealtime()
        val need = when {
            current == null -> now - replanAt > 8000
            off > 45 && now - replanAt > 20000 -> true
            else -> false
        }
        if (!need) return
        if (loc.longitude !in 73.0..135.5 || loc.latitude !in 3.0..54.0) {
            replanAt = now
            post(if (loc.latitude == 0.0 && loc.longitude == 0.0) "还没有有效定位" else "定位不在国内，高德无法规划骑行")
            return
        }
        routeJob = scope.launch {
            try {
                val key = Prefs.amapKey(this@NavService)
                if (key.isBlank()) {
                    post("请先填写 Web 服务 Key")
                    return@launch
                }
                post("正在向高德规划路线")
                val target = parsePoint(dest) ?: Amap.geocode(key, dest)
                val built = Amap.bicycle(key, here, target)
                route = built
                routeEpoch++
                if (simulating) simAlong = 0.0
                replanAt = SystemClock.elapsedRealtime()
                val km = built.distanceM / 1000.0
                post("路线 ${"%.1f".format(km)} km")
                val main = android.os.Handler(Looper.getMainLooper())
                main.post { routeListener?.invoke(built) }
            } catch (e: Exception) {
                replanAt = SystemClock.elapsedRealtime()
                post(e.message ?: "规划失败")
            }
        }
    }

    private fun parsePoint(text: String): LatLng? {
        val p = text.split(",")
        if (p.size != 2) return null
        val lng = p[0].trim().toDoubleOrNull() ?: return null
        val lat = p[1].trim().toDoubleOrNull() ?: return null
        if (lng !in -180.0..180.0 || lat !in -90.0..90.0) return null
        return LatLng(lng, lat)
    }

    private fun sendNav(here: LatLng, loc: Location?) {
        val ride = route
        val progress = ride?.progress(here.lng, here.lat)
        val remain = progress?.remain ?: 0.0
        val speed = if (simulating) speedKmh else if (loc != null && loc.hasSpeed() && loc.speed > 1.2f) loc.speed * 3.6 else speedKmh
        val eta = when {
            ride == null -> 0
            speed > 1.2 -> (remain / (speed / 3.6) / 60.0).roundToInt().coerceAtLeast(1)
            ride.distanceM > 1 -> (ride.durationSec * (remain / ride.distanceM) / 60.0).roundToInt()
            else -> 0
        }
        val packet = Proto.nav(
            speedX10 = (speedKmh * 10).roundToInt().coerceIn(0, 3000),
            bearingX10 = (bearing * 10).roundToInt().coerceIn(0, 3599),
            distTurnM = (progress?.distTurn ?: 0.0).roundToInt().coerceAtLeast(0),
            remainM = remain.roundToInt().coerceAtLeast(0),
            etaMin = eta.coerceAtLeast(0),
            maneuver = progress?.maneuver ?: 1,
            latE7 = Geo.e7(here.lat),
            lngE7 = Geo.e7(here.lng),
            zoom = ZOOM,
            name = progress?.name ?: ""
        )
        ble.write(packet, false)
    }

    private fun maybeMap(here: LatLng) {
        if (!ble.ready.get() || mapJob?.isActive == true) return
        val now = SystemClock.elapsedRealtime()
        val epochChanged = routeEpoch != mapEpoch
        if (!epochChanged && now < mapRetryAt) return
        val moved = if (mapAt == 0L) Double.MAX_VALUE else Geo.haversine(here.lng, here.lat, mapLng, mapLat)
        val due = mapAt == 0L || epochChanged || moved > 500.0 || now - mapAt > 120000L
        if (!due || (mapAt != 0L && now - mapAt < 4000L && !epochChanged)) return
        val epoch = routeEpoch
        val ride = route
        val center = here
        mapJob = scope.launch {
            try {
                post("正在下载周围地图…")
                val packet = MapVec.build(center, ride, Prefs.amapKey(this@NavService))
                if (packet.payload.isEmpty()) {
                    mapRetryAt = SystemClock.elapsedRealtime() + 12000L
                    post("这一带还没有可画的道路")
                    return@launch
                }
                if (!packet.basemap && mapAt != 0L && epoch == mapEpoch) {
                    mapRetryAt = SystemClock.elapsedRealtime() + 12000L
                    post("周边道路暂时没取到，先用上一幅路网")
                    return@launch
                }
                ble.write(
                    Proto.roads(Geo.e7(center.lat), Geo.e7(center.lng), packet.payload.size, packet.ways, packet.points),
                    true
                )
                val chunk = (ble.mtu - 3 - 5).coerceIn(20, 180)
                var offset = 0
                val bytes = packet.payload
                while (offset < bytes.size) {
                    val n = minOf(chunk, bytes.size - offset)
                    ble.write(Proto.chunk(offset, bytes.size, bytes.copyOfRange(offset, offset + n)), true)
                    offset += n
                }
                mapLat = center.lat
                mapLng = center.lng
                mapAt = SystemClock.elapsedRealtime()
                mapRetryAt = 0L
                mapEpoch = epoch
                val sizeText = if (bytes.size >= 1024) "${bytes.size / 1024}KB" else "${bytes.size}字节"
                if (packet.basemap) {
                    post("地图已更新 $sizeText")
                } else {
                    post("周边地图暂时没取到，先画出路线")
                }
            } catch (e: Exception) {
                mapRetryAt = SystemClock.elapsedRealtime() + 8000L
                post(e.message ?: "路网发送失败")
            }
        }
    }

    private var bleLine = "蓝牙未连接"
    private var navLine = ""

    private fun postBle(text: String) {
        bleLine = text
        show()
    }

    private fun post(text: String) {
        navLine = text
        show()
    }

    private fun show() {
        val text = listOf(bleLine, navLine).filter { it.isNotBlank() }.joinToString("\n")
        statusText = text
        val main = android.os.Handler(Looper.getMainLooper())
        main.post { listener?.invoke(text) }
        val nm = getSystemService(NotificationManager::class.java)
        nm.notify(1, notification(text.replace('\n', ' ')))
    }

    private fun startInForeground(text: String) {
        if (Build.VERSION.SDK_INT >= 26) {
            val channel = NotificationChannel("bikehud", "骑行导航", NotificationManager.IMPORTANCE_LOW)
            getSystemService(NotificationManager::class.java).createNotificationChannel(channel)
        }
        val notification = notification(text)
        val type = if (Build.VERSION.SDK_INT >= 34) {
            ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION or ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE
        } else {
            ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION
        }
        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(1, notification, type)
        } else {
            startForeground(1, notification)
        }
    }

    private fun notification(text: String) = NotificationCompat.Builder(this, "bikehud")
        .setContentTitle("自行车导航")
        .setContentText(text)
        .setSmallIcon(android.R.drawable.ic_menu_mylocation)
        .setOngoing(true)
        .build()

    companion object {
        const val ACTION_CONNECT = "connect"
        const val ACTION_NAV = "nav"
        const val ACTION_SIM = "sim"
        const val ACTION_STOP = "stop"
        const val EXTRA_DEST = "dest"
        const val EXTRA_NAME = "name"
        var routeListener: ((RideRoute) -> Unit)? = null
        var simListener: ((LatLng, Double) -> Unit)? = null
        @Volatile var simulating = false
        @Volatile var simRate = 8.0
        const val ZOOM = 16
        @Volatile var statusText = "未启动"
        var listener: ((String) -> Unit)? = null
    }
}
