package com.bikehud.nav

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.BluetoothLeScanner
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.locks.ReentrantLock

/**
 * 写入一律等系统回调再发下一包，避免上一包的迟到回调被当成这一包的确认。
 * 地图分包用无响应写，靠回调做流控；码表经 FFE2 通知回报整帧校验结果。
 */
class BleLink(
    private val context: Context,
    private val onStatus: (String) -> Unit,
    private val onNotify: (ByteArray) -> Unit,
    private val onReady: () -> Unit
) {
    @Volatile var mtu: Int = 23
        private set
    @Volatile var phy2m = false
        private set
    @Volatile var hasNotify = false
        private set
    @Volatile var safeMode = false
    val ready = AtomicBoolean(false)

    private val serviceUuid = UUID.fromString("0000ffe0-0000-1000-8000-00805f9b34fb")
    private val charUuid = UUID.fromString("0000ffe1-0000-1000-8000-00805f9b34fb")
    private val noteUuid = UUID.fromString("0000ffe2-0000-1000-8000-00805f9b34fb")
    private val cccdUuid = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
    private val main = Handler(Looper.getMainLooper())
    private val lock = ReentrantLock(true)
    @Volatile private var pending: CountDownLatch? = null
    @Volatile private var pendingStatus = 0
    @Volatile private var gatt: BluetoothGatt? = null
    @Volatile private var characteristic: BluetoothGattCharacteristic? = null
    private var scanner: BluetoothLeScanner? = null
    private var scanCallback: ScanCallback? = null
    @Volatile private var scanning = false
    @Volatile private var wanted = false
    @Volatile private var directTried = false
    private var connectStarted = 0L

    private class Waiter {
        val latch = CountDownLatch(1)
        @Volatile var status = -1
    }

    private val frameWaiters = ConcurrentHashMap<Int, Waiter>()

    private val callback = object : BluetoothGattCallback() {
        @SuppressLint("MissingPermission")
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (newState == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) {
                onStatus("已连接，协商传输参数")
                g.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH)
                if (Build.VERSION.SDK_INT >= 26) {
                    g.setPreferredPhy(BluetoothDevice.PHY_LE_2M_MASK, BluetoothDevice.PHY_LE_2M_MASK, BluetoothDevice.PHY_OPTION_NO_PREFERRED)
                }
                main.postDelayed({ if (gatt === g) g.requestMtu(247) }, 150)
                return
            }
            val wasReady = ready.getAndSet(false)
            characteristic = null
            pending?.countDown()
            frameWaiters.values.forEach { it.latch.countDown() }
            try {
                g.close()
            } catch (_: Exception) {
            }
            if (gatt === g) gatt = null
            if (!wanted) {
                onStatus("蓝牙已断开")
                return
            }
            val quick = !wasReady && SystemClock.elapsedRealtime() - connectStarted < 35000
            onStatus(if (wasReady) "蓝牙断开，正在重连" else "连接失败（$status），重新搜索")
            main.postDelayed({ if (wanted && gatt == null && !scanning) startScan() }, if (quick) 800L else 1500L)
        }

        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
            if (status == BluetoothGatt.GATT_SUCCESS) this@BleLink.mtu = mtu
            g.discoverServices()
        }

        override fun onPhyUpdate(g: BluetoothGatt, txPhy: Int, rxPhy: Int, status: Int) {
            phy2m = txPhy == BluetoothDevice.PHY_LE_2M
        }

        override fun onPhyRead(g: BluetoothGatt, txPhy: Int, rxPhy: Int, status: Int) {
            phy2m = txPhy == BluetoothDevice.PHY_LE_2M
        }

        @SuppressLint("MissingPermission")
        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            val service = g.getService(serviceUuid)
            val ch = service?.getCharacteristic(charUuid)
            if (ch == null) {
                onStatus("没有找到码表服务")
                return
            }
            characteristic = ch
            val note = service.getCharacteristic(noteUuid)
            val cccd = note?.getDescriptor(cccdUuid)
            if (note == null || cccd == null) {
                hasNotify = false
                markReady("码表已连接（固件较旧，请刷新新固件）")
                return
            }
            hasNotify = true
            g.setCharacteristicNotification(note, true)
            val value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
            val ok = if (Build.VERSION.SDK_INT >= 33) {
                g.writeDescriptor(cccd, value) == 0
            } else {
                @Suppress("DEPRECATION")
                cccd.value = value
                @Suppress("DEPRECATION")
                g.writeDescriptor(cccd)
            }
            if (!ok) markReady("码表已就绪（通知未开启）")
        }

        override fun onDescriptorWrite(g: BluetoothGatt, descriptor: BluetoothGattDescriptor, status: Int) {
            if (descriptor.uuid == cccdUuid) markReady("码表已就绪")
        }

        override fun onCharacteristicWrite(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, status: Int) {
            pendingStatus = status
            pending?.countDown()
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray) {
            handleNotify(value)
        }

        @Deprecated("Deprecated in Java")
        override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic) {
            if (Build.VERSION.SDK_INT >= 33) return
            @Suppress("DEPRECATION")
            handleNotify(characteristic.value ?: return)
        }
    }

    @SuppressLint("MissingPermission")
    private fun markReady(text: String) {
        if (ready.getAndSet(true)) return
        val g = gatt
        if (g != null && Build.VERSION.SDK_INT >= 26) {
            try {
                g.readPhy()
            } catch (_: Exception) {
            }
        }
        onStatus(text)
        Prefs.setBoardAddress(context, g?.device?.address.orEmpty())
        onReady()
    }

    private fun handleNotify(value: ByteArray) {
        if (value.isEmpty()) return
        if ((value[0].toInt() and 0xff) == 0x83 && value.size >= 4) {
            val id = (value[1].toInt() and 0xff) or ((value[2].toInt() and 0xff) shl 8)
            frameWaiters[id]?.let {
                it.status = value[3].toInt() and 0xff
                it.latch.countDown()
            }
        }
        onNotify(value)
    }

    fun connect() {
        val manager = context.getSystemService(BluetoothManager::class.java)
        val adapter = manager?.adapter ?: throw IllegalStateException("这台手机没有蓝牙")
        if (!adapter.isEnabled) throw IllegalStateException("请先打开蓝牙")
        if (ready.get() || gatt != null || scanning) return
        wanted = true
        directTried = false
        val saved = Prefs.boardAddress(context)
        if (saved.isNotBlank() && BluetoothAdapterCompat.valid(saved)) {
            directTried = true
            onStatus("正在连接上次的码表")
            main.post { openGatt(adapter.getRemoteDevice(saved)) }
            main.postDelayed({
                if (wanted && !ready.get() && !scanning) {
                    closeGatt()
                    startScan()
                }
            }, 6000)
            return
        }
        main.post { startScan() }
    }

    @SuppressLint("MissingPermission")
    private fun openGatt(device: BluetoothDevice) {
        closeGatt()
        connectStarted = SystemClock.elapsedRealtime()
        gatt = device.connectGatt(context, false, callback, BluetoothDevice.TRANSPORT_LE)
    }

    @SuppressLint("MissingPermission")
    private fun closeGatt() {
        val g = gatt ?: return
        gatt = null
        try {
            g.disconnect()
            g.close()
        } catch (_: Exception) {
        }
    }

    @SuppressLint("MissingPermission")
    private fun startScan() {
        if (!wanted || scanning) return
        val manager = context.getSystemService(BluetoothManager::class.java)
        val adapter = manager?.adapter
        if (adapter == null || !adapter.isEnabled) {
            onStatus("请先打开蓝牙")
            return
        }
        val found = adapter.bluetoothLeScanner ?: run {
            onStatus("无法扫描蓝牙")
            return
        }
        scanner = found
        onStatus("正在搜索 BikeHud")
        val seen = java.util.Collections.synchronizedSet(linkedSetOf<String>())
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
                onStatus("找到码表，正在连接")
                main.post { openGatt(result.device) }
            }

            override fun onScanFailed(errorCode: Int) {
                scanning = false
                onStatus("扫描失败 $errorCode")
            }
        }
        scanCallback = cb
        scanning = true
        try {
            found.startScan(emptyList<ScanFilter>(), settings, cb)
        } catch (e: Exception) {
            scanning = false
            onStatus(e.message ?: "扫描失败")
            return
        }
        main.postDelayed({
            if (!scanning || scanCallback !== cb) return@postDelayed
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
            if (wanted) main.postDelayed({ if (wanted && gatt == null) startScan() }, 5000)
        }, 15000)
    }

    @SuppressLint("MissingPermission")
    fun disconnect() {
        wanted = false
        ready.set(false)
        scanning = false
        scanCallback?.let { cb ->
            try {
                scanner?.stopScan(cb)
            } catch (_: Exception) {
            }
        }
        scanCallback = null
        closeGatt()
        characteristic = null
        pending?.countDown()
    }

    /** 等到系统确认这一包已经交给蓝牙栈；失败抛异常。 */
    @SuppressLint("MissingPermission")
    fun write(data: ByteArray, withResponse: Boolean, timeoutMs: Long = 2500) {
        lock.lock()
        try {
            var tries = 0
            while (true) {
                val g = gatt ?: throw IllegalStateException("未连接")
                val c = characteristic ?: throw IllegalStateException("未就绪")
                val type = if (withResponse) {
                    BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                } else {
                    BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
                }
                val latch = CountDownLatch(1)
                pending = latch
                pendingStatus = 0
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
                if (ok) {
                    if (!latch.await(timeoutMs, TimeUnit.MILLISECONDS)) throw IllegalStateException("蓝牙写入超时")
                    if (!ready.get() && characteristic == null) throw IllegalStateException("蓝牙已断开")
                    if (pendingStatus != BluetoothGatt.GATT_SUCCESS) throw IllegalStateException("蓝牙写入失败 $pendingStatus")
                    return
                }
                pending = null
                if (++tries > 120) throw IllegalStateException("蓝牙一直忙")
                Thread.sleep(5)
            }
        } finally {
            lock.unlock()
        }
    }

    /**
     * 发一整帧地图。返回码表回报的状态：0 成功，-1 超时，其余见固件 FRAME_*。
     */
    fun sendFrame(frame: Proto.Frame, progress: (Int) -> Unit): Int {
        val waiter = Waiter()
        frameWaiters[frame.id] = waiter
        try {
            write(frame.header, true)
            val chunk = (mtu - 3 - 4).coerceIn(20, 240)
            var offset = 0
            var shown = -1
            val bytes = frame.z
            while (offset < bytes.size) {
                val n = minOf(chunk, bytes.size - offset)
                write(Proto.chunk(offset, bytes, n), safeMode)
                offset += n
                val pct = offset * 100 / bytes.size
                if (pct / 5 != shown) {
                    shown = pct / 5
                    progress(pct)
                }
            }
            write(Proto.commit(frame.id), true)
            if (!hasNotify) return 0
            if (!waiter.latch.await(8000, TimeUnit.MILLISECONDS)) return -1
            return waiter.status
        } finally {
            frameWaiters.remove(frame.id)
        }
    }
}

private object BluetoothAdapterCompat {
    fun valid(address: String): Boolean = android.bluetooth.BluetoothAdapter.checkBluetoothAddress(address)
}
