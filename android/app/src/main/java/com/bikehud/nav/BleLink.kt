package com.bikehud.nav

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.BluetoothLeScanner
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.Handler
import android.os.Looper
import java.util.UUID
import java.util.concurrent.Semaphore
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

class BleLink(private val context: Context, private val onStatus: (String) -> Unit) {
    var mtu: Int = 23
        private set
    val ready = AtomicBoolean(false)

    private val serviceUuid = UUID.fromString("0000ffe0-0000-1000-8000-00805f9b34fb")
    private val charUuid = UUID.fromString("0000ffe1-0000-1000-8000-00805f9b34fb")
    private val wrote = Semaphore(0)
    private val writeLock = Any()
    private var gatt: BluetoothGatt? = null
    private var characteristic: BluetoothGattCharacteristic? = null
    private var scanner: BluetoothLeScanner? = null
    private var scanCallback: ScanCallback? = null
    private var scanning = false

    private val callback = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (newState == BluetoothProfile.STATE_CONNECTED) {
                onStatus("已连接，协商传输")
                g.requestMtu(247)
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                ready.set(false)
                characteristic = null
                onStatus("蓝牙已断开")
            }
        }

        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
            if (status == BluetoothGatt.GATT_SUCCESS) this@BleLink.mtu = mtu
            g.discoverServices()
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            val ch = g.getService(serviceUuid)?.getCharacteristic(charUuid)
            if (ch == null) {
                onStatus("没有找到码表服务")
                return
            }
            characteristic = ch
            g.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH)
            ready.set(true)
            onStatus("码表已就绪")
        }

        override fun onCharacteristicWrite(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, status: Int) {
            wrote.release()
        }
    }

    @SuppressLint("MissingPermission")
    fun connect() {
        val manager = context.getSystemService(BluetoothManager::class.java)
        val adapter = manager?.adapter ?: throw IllegalStateException("这台手机没有蓝牙")
        if (!adapter.isEnabled) throw IllegalStateException("请先打开蓝牙")
        disconnect()
        onStatus("正在搜索 BikeHud")
        val found = adapter.bluetoothLeScanner ?: throw IllegalStateException("无法扫描蓝牙")
        scanner = found
        val seen = java.util.Collections.synchronizedSet(linkedSetOf<String>())
        val main = Handler(Looper.getMainLooper())
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        val cb = object : ScanCallback() {
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                val record = result.scanRecord
                val name = record?.deviceName ?: result.device.name
                if (!name.isNullOrBlank()) seen.add(name)
                val uuidHit = record?.serviceUuids?.any { it.uuid == serviceUuid } == true
                if (name != "BikeHud" && !uuidHit) return
                if (!scanning) return
                scanning = false
                try {
                    found.stopScan(this)
                } catch (_: Exception) {
                }
                onStatus("正在连接")
                main.post {
                    gatt = result.device.connectGatt(context, false, callback, BluetoothDevice.TRANSPORT_LE)
                }
            }

            override fun onScanFailed(errorCode: Int) {
                scanning = false
                onStatus("扫描失败 $errorCode")
            }
        }
        scanCallback = cb
        scanning = true
        found.startScan(emptyList<ScanFilter>(), settings, cb)
        main.postDelayed({
            if (!scanning) return@postDelayed
            scanning = false
            try {
                found.stopScan(cb)
            } catch (_: Exception) {
            }
            val nearby = seen.toList().take(5).joinToString("、")
            onStatus(
                if (seen.isEmpty()) "没扫到蓝牙设备。请打开手机定位开关，并靠近码表"
                else "没找到 BikeHud。附近有：$nearby"
            )
        }, 20000)
    }

    @SuppressLint("MissingPermission")
    fun disconnect() {
        ready.set(false)
        scanning = false
        scanCallback?.let { cb ->
            try {
                scanner?.stopScan(cb)
            } catch (_: Exception) {
            }
        }
        scanCallback = null
        gatt?.close()
        gatt = null
        characteristic = null
    }

    @SuppressLint("MissingPermission")
    fun write(data: ByteArray, withResponse: Boolean) {
        synchronized(writeLock) {
        val g = gatt ?: throw IllegalStateException("未连接")
        val c = characteristic ?: throw IllegalStateException("未就绪")
        val type = if (withResponse) {
            BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
        } else {
            BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
        }
        wrote.drainPermits()
        val ok = if (Build.VERSION.SDK_INT >= 33) {
            g.writeCharacteristic(c, data, type) == 0
        } else {
            @Suppress("DEPRECATION")
            c.writeType = type
            @Suppress("DEPRECATION")
            c.value = data
            @Suppress("DEPRECATION")
            g.writeCharacteristic(c)
        }
        if (!ok) throw IllegalStateException("蓝牙写入失败")
        val wait = if (withResponse) 1500L else 40L
        if (!wrote.tryAcquire(wait, TimeUnit.MILLISECONDS) && withResponse) {
            throw IllegalStateException("码表没有确认这帧地图")
        }
        }
    }
}
