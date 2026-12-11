// Netplay messages on the emulator screen and the end of the game when a player leaves.
package me.magnum.melonds.ui.netplay

import android.app.Activity
import android.widget.Toast
import androidx.appcompat.app.AlertDialog
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleOwner
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import me.magnum.melonds.MelonNetplay
import me.magnum.melonds.R

object NetplayGameMonitor {

    fun <T> attach(activity: T, exitEmulator: () -> Unit) where T : Activity, T : LifecycleOwner {
        if (!MelonNetplay.isGameActive()) return

        activity.lifecycleScope.launch {
            activity.repeatOnLifecycle(Lifecycle.State.STARTED) {
                var lastDesyncCount = 0
                while (isActive) {
                    var endReason: String? = null
                    for (event in MelonNetplay.pollEvents()) {
                        when (event.type) {
                            MelonNetplay.Event.Type.CHAT -> toast(activity, "${event.sender}: ${event.text}")
                            MelonNetplay.Event.Type.PEER_LOST -> endReason = activity.getString(R.string.netplay_player_left)
                            MelonNetplay.Event.Type.ERROR -> endReason = event.text
                            else -> Unit
                        }
                    }

                    val lagSlot = MelonNetplay.consumeLagSlot()
                    if (lagSlot >= 0) {
                        val name = MelonNetplay.playerName(lagSlot).ifEmpty { "${lagSlot + 1}" }
                        toast(activity, activity.getString(R.string.netplay_waiting_for, name))
                    }

                    val desyncs = MelonNetplay.desyncCount()
                    if (desyncs > lastDesyncCount && lastDesyncCount == 0) toast(activity, activity.getString(R.string.netplay_desync))
                    lastDesyncCount = desyncs

                    if (endReason == null && MelonNetplay.isGameActive() && MelonNetplay.isAborted()) {
                        endReason = activity.getString(R.string.netplay_player_left)
                    }
                    if (endReason != null) {
                        showEndDialog(activity, endReason, exitEmulator)
                        return@repeatOnLifecycle
                    }
                    delay(250)
                }
            }
        }
    }

    private fun toast(activity: Activity, text: String) {
        Toast.makeText(activity, text, Toast.LENGTH_SHORT).show()
    }

    private fun showEndDialog(activity: Activity, reason: String, exitEmulator: () -> Unit) {
        if (activity.isFinishing) return
        AlertDialog.Builder(activity)
            .setTitle(R.string.netplay_game_over)
            .setMessage(reason)
            .setCancelable(false)
            .setPositiveButton(android.R.string.ok) { _, _ -> exitEmulator() }
            .show()
    }
}
