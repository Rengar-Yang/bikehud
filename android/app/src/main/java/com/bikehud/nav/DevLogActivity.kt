package com.bikehud.nav

import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.widget.ScrollView
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity

class DevLogActivity : AppCompatActivity() {
    private val main = Handler(Looper.getMainLooper())
    private lateinit var logText: TextView
    private lateinit var scroll: ScrollView
    private var stickBottom = true
    private var lastText = ""

    private val onLine: (DevLog.Line) -> Unit = {
        main.post { refresh(fromNewLine = true) }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_dev_log)
        logText = findViewById(R.id.logText)
        scroll = findViewById(R.id.scroll)
        findViewById<TextView>(R.id.close).setOnClickListener { finish() }
        findViewById<TextView>(R.id.clear).setOnClickListener {
            DevLog.clear()
            lastText = ""
            refresh(fromNewLine = true)
        }
        findViewById<TextView>(R.id.share).setOnClickListener {
            val send = Intent(Intent.ACTION_SEND).apply {
                type = "text/plain"
                putExtra(Intent.EXTRA_SUBJECT, "BikeHud 日志")
                putExtra(Intent.EXTRA_TEXT, DevLog.snapshot())
            }
            startActivity(Intent.createChooser(send, "分享日志"))
        }
        scroll.setOnScrollChangeListener { _, _, scrollY, _, _ ->
            val child = scroll.getChildAt(0) ?: return@setOnScrollChangeListener
            val diff = child.bottom - (scroll.height + scrollY)
            stickBottom = diff < 80
        }
        refresh(fromNewLine = true)
    }

    override fun onResume() {
        super.onResume()
        DevLog.addListener(onLine)
        Prefs.setDevMode(this, true)
    }

    override fun onPause() {
        DevLog.removeListener(onLine)
        super.onPause()
    }

    private fun refresh(fromNewLine: Boolean) {
        val text = DevLog.snapshot()
        if (text == lastText) return
        lastText = text
        val keep = stickBottom
        logText.text = text
        if (keep) {
            scroll.post {
                scroll.fullScroll(ScrollView.FOCUS_DOWN)
            }
        }
        if (fromNewLine) {
            /* 新行到达且用户在底部时跟到底；上翻阅读时不抢滚动 */
        }
    }
}
