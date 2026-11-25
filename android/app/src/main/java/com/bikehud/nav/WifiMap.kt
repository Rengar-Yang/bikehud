package com.bikehud.nav

import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.net.wifi.WifiManager
import android.net.wifi.WifiNetworkSpecifier
import android.os.Build
import java.io.OutputStream
import java.net.HttpURLConnection
import java.net.InetSocketAddress
import java.net.Socket
import java.net.URL
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicReference

/**
 * 大地图走码表 SoftAP（BikeHud / bikehud12），导航小包仍走 BLE。
 * 用 NetworkRequest 临时连 SoftAP 传图，尽量不影响手机默认上网。
 */
object WifiMap {
    private const val SSID = "BikeHud"
    private const val PASS = "bikehud12"
    private const val HOST = "192.168.4.1"
    private const val PORT = 8080

    private val lastOk = AtomicLong(0)
    private val lastFail = AtomicLong(0)

    @Volatile
    var lastError: String? = null
        private set

    fun isPhoneWifiOn(context: Context): Boolean {
        val wm = context.applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
            ?: return false
        @Suppress("DEPRECATION")
        return wm.isWifiEnabled
    }

    fun send(context: Context, center: LatLng, payload: ByteArray): Boolean {
        lastError = null
        if (payload.isEmpty()) {
            lastError = "地图数据为空"
            return false
        }
        if (!isPhoneWifiOn(context)) {
            lastError = "手机WiFi已关闭，无法连码表热点"
            DevLog.w("WiFi", lastError!!)
            return false
        }
        val body = pack(center, payload)
        /* 1) 已在同网段则直接 POST */
        if (tryDirect(body)) {
            lastOk.set(System.currentTimeMillis())
            DevLog.i("WiFi", "直连发图成功 ${payload.size}B")
            return true
        }
        /* 2) 请求连 SoftAP 再发 */
        if (Build.VERSION.SDK_INT >= 29 && tryViaSoftAp(context, body)) {
            lastOk.set(System.currentTimeMillis())
            DevLog.i("WiFi", "SoftAP发图成功 ${payload.size}B")
            return true
        }
        if (lastError.isNullOrBlank()) {
            lastError = "连不上码表热点 BikeHud，请开WiFi并允许连接"
        }
        lastFail.set(System.currentTimeMillis())
        return false
    }

    private fun pack(center: LatLng, payload: ByteArray): ByteArray {
        val body = ByteArray(12 + payload.size)
        body[0] = 'B'.code.toByte()
        body[1] = 'H'.code.toByte()
        body[2] = 'M'.code.toByte()
        body[3] = 'P'.code.toByte()
        putU32(body, 4, Geo.e7(center.lat))
        putU32(body, 8, Geo.e7(center.lng))
        payload.copyInto(body, 12)
        return body
    }

    private fun tryDirect(body: ByteArray): Boolean {
        return try {
            val conn = (URL("http://$HOST:$PORT/map").openConnection() as HttpURLConnection).apply {
                connectTimeout = 600
                readTimeout = 10000
                doOutput = true
                requestMethod = "POST"
                setRequestProperty("Content-Type", "application/octet-stream")
                setFixedLengthStreamingMode(body.size)
            }
            try {
                conn.outputStream.use { it.write(body) }
                val code = conn.responseCode
                val ok = code in 200..299
                if (!ok) DevLog.w("WiFi", "直连 HTTP $code")
                ok
            } finally {
                conn.disconnect()
            }
        } catch (e: Exception) {
            DevLog.d("WiFi", "直连失败: ${e.javaClass.simpleName} ${e.message}")
            false
        }
    }

    private fun tryViaSoftAp(context: Context, body: ByteArray): Boolean {
        if (Build.VERSION.SDK_INT < 29) return false
        val cm = context.getSystemService(ConnectivityManager::class.java) ?: return false
        val specifier = WifiNetworkSpecifier.Builder()
            .setSsid(SSID)
            .setWpa2Passphrase(PASS)
            .build()
        val request = NetworkRequest.Builder()
            .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
            .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
            .setNetworkSpecifier(specifier)
            .build()
        val networkRef = AtomicReference<Network?>(null)
        val latch = CountDownLatch(1)
        val cb = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) {
                networkRef.set(network)
                latch.countDown()
            }

            override fun onUnavailable() {
                latch.countDown()
            }
        }
        return try {
            DevLog.i("WiFi", "请求连接 SoftAP $SSID …")
            cm.requestNetwork(request, cb)
            /* 缩短等待，避免 SoftAP 长时间占射频把 BLE 冲断 */
            if (!latch.await(8, TimeUnit.SECONDS) || networkRef.get() == null) {
                lastError =
                    "SoftAP超时：请开手机WiFi；若连着其他网，系统弹窗连 BikeHud 时点允许"
                DevLog.w("WiFi", lastError!!)
                return false
            }
            val net = networkRef.get()!!
            postOnNetwork(net, body)
        } catch (e: Exception) {
            DevLog.e("WiFi", "SoftAP 传图异常: ${e.message}", e)
            false
        } finally {
            try {
                cm.unregisterNetworkCallback(cb)
            } catch (_: Exception) {
            }
        }
    }

    private fun postOnNetwork(network: Network, body: ByteArray): Boolean {
        /* HTTP 可能比 AP 晚几百毫秒起来，探活多试几次 */
        var probed = false
        for (i in 1..6) {
            try {
                Socket().use { probe ->
                    network.bindSocket(probe)
                    probe.soTimeout = 1500
                    probe.connect(InetSocketAddress(HOST, PORT), 1500)
                }
                probed = true
                break
            } catch (e: Exception) {
                DevLog.d("WiFi", "探活 $i/6: ${e.javaClass.simpleName}")
                try {
                    Thread.sleep(400L * i)
                } catch (_: InterruptedException) {
                }
            }
        }
        if (!probed) {
            lastError = "AP POST超时：已连上BikeHud但8080无响应（码表HTTP未起来）"
            DevLog.w("WiFi", lastError!!)
            return false
        }
        return try {
            val conn = network.openConnection(URL("http://$HOST:$PORT/map")) as HttpURLConnection
            conn.connectTimeout = 5000
            conn.readTimeout = 20000
            conn.doOutput = true
            conn.requestMethod = "POST"
            conn.setRequestProperty("Content-Type", "application/octet-stream")
            conn.setFixedLengthStreamingMode(body.size)
            try {
                conn.outputStream.use { out: OutputStream -> out.write(body) }
                val code = conn.responseCode
                val ok = code in 200..299
                if (!ok) {
                    lastError = "SoftAP HTTP $code"
                    DevLog.w("WiFi", lastError!!)
                }
                ok
            } finally {
                conn.disconnect()
            }
        } catch (e: Exception) {
            lastError = "AP POST超时: ${e.message}"
            DevLog.w("WiFi", lastError!!)
            false
        }
    }

    private fun putU32(buf: ByteArray, at: Int, v: Int) {
        buf[at] = (v and 0xff).toByte()
        buf[at + 1] = (v ushr 8 and 0xff).toByte()
        buf[at + 2] = (v ushr 16 and 0xff).toByte()
        buf[at + 3] = (v ushr 24 and 0xff).toByte()
    }
}
