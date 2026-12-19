package nativelib

import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.text.BasicText
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView

/** Loads the library and shows text only: for a snapshot, which cannot hold a native thread's stack. */
@Composable fun Ready() { BasicText("library: " + SurfaceProbe.state()) }

/** A SurfaceView between two texts, drawn on by the library's own thread while it has a surface. */
@Composable private fun Player(gl: Boolean) {
    Column {
        BasicText("above")
        AndroidView(modifier = Modifier.fillMaxWidth().height(200.dp), factory = { context ->
            SurfaceView(context).apply {
                holder.addCallback(object : SurfaceHolder.Callback {
                    var running = false
                    override fun surfaceCreated(h: SurfaceHolder) {}
                    override fun surfaceChanged(h: SurfaceHolder, format: Int, w: Int, height: Int) {
                        if (running) SurfaceProbe.stop()
                        running = true
                        SurfaceProbe.start(h.surface, gl, 16)
                    }
                    override fun surfaceDestroyed(h: SurfaceHolder) { if (running) SurfaceProbe.stop(); running = false }
                })
            }
        })
        BasicText("below")
    }
}

@Composable fun Pixels() = Player(gl = false)
@Composable fun OpenGl() = Player(gl = true)
