package psdk.probe

import android.util.Log
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.text.BasicText
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import com.scorbutics.litergss.LiteRgssSurfaceView
import com.scorbutics.litergss.NativeSurface
import com.scorbutics.rubyvm.LibraryConfig
import com.scorbutics.rubyvm.LogListener
import com.scorbutics.rubyvm.LogMessage
import com.scorbutics.rubyvm.RubyInterpreter
import com.scorbutics.rubyvm.RubyVMPaths
import com.scorbutics.rubyvm.execute
import java.util.concurrent.CountDownLatch

/** The library loaded and its files unpacked, no interpreter: for the snapshot. */
@Composable fun Ready() {
    LibraryConfig.libraryName = "rgss_runtime"
    val context = LocalContext.current
    val state = remember {
        try {
            RubyVMPaths.getDefaultPaths(context).rubyBaseDir + (if (NativeSurface.isReuseSharedWindowEnabled()) " shared" else "")
        } catch (e: Throwable) {  // the renderer's answer does not say the cause
            throw e.also { it.printStackTrace() }
        }
    }
    BasicText("ruby: $state")
}

/** At a game's 60 frames a second, and as fast as it goes (what a frame costs). */
@Composable fun Game() = Screen(60)
@Composable fun Uncapped() = Screen(0)

/** The app's own SurfaceView and interpreter classes, as GameActivity uses them, with drawing.rb as the game. */
@Composable private fun Screen(rate: Int) {
    Column {
        BasicText("above")
        AndroidView(modifier = Modifier.fillMaxWidth().height(200.dp), factory = { context ->
            LibraryConfig.libraryName = "rgss_runtime"
            NativeSurface.setReuseSharedWindow(true)
            LiteRgssSurfaceView(context).apply {
                onSurfaceReady = { w, h ->
                    say("surface $w x $h")
                    Thread {
                        val paths = RubyVMPaths.getDefaultPaths(context)
                        val vm = RubyInterpreter.create(".", paths.rubyBaseDir, paths.nativeLibsDir, object : LogListener {
                            override fun onLogMessage(message: LogMessage) = say(message.toString())
                        })
                        vm.enableLogging()
                        val code = "RATE = $rate\n" + Thread.currentThread().contextClassLoader!!.getResource("drawing.rb")!!.readText()
                        vm.execute(code, CountDownLatch(1)) { say("the script ended: $it") }
                    }.start()
                }
                onSurfaceLost = { NativeSurface.requestClose() }
            }
        })
        BasicText("below")
    }
}

private fun say(text: String) { Log.i("psdk.probe", text); System.err.println("[engine] $text") }
