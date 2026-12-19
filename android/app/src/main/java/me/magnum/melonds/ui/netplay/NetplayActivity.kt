// Netplay lobby screen for one ROM: create or join a room, chat and start the game.
package me.magnum.melonds.ui.netplay

import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import androidx.activity.result.contract.ActivityResultContracts
import androidx.core.content.ContextCompat
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.viewModels
import androidx.appcompat.app.AppCompatActivity
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import dagger.hilt.android.AndroidEntryPoint
import me.magnum.melonds.domain.model.rom.Rom
import me.magnum.melonds.parcelables.RomParcelable
import me.magnum.melonds.ui.emulator.EmulatorActivity
import me.magnum.melonds.ui.netplay.ui.NetplayScreen
import me.magnum.melonds.ui.netplay.ui.RomActions
import me.magnum.melonds.ui.theme.MelonTheme

@AndroidEntryPoint
class NetplayActivity : AppCompatActivity() {

    companion object {
        const val KEY_ROM = "rom"

        fun getIntent(context: Context, rom: Rom): Intent {
            return Intent(context, NetplayActivity::class.java).apply {
                putExtra(KEY_ROM, RomParcelable(rom))
            }
        }
    }

    private val viewModel: NetplayViewModel by viewModels()

    private val localNetworkPermission = registerForActivityResult(ActivityResultContracts.RequestPermission()) { }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        requestLocalNetworkPermission()

        setContent {
            val state by viewModel.state.collectAsStateWithLifecycle()

            LaunchedEffect(Unit) {
                viewModel.launchGame.collect { rom ->
                    startActivity(EmulatorActivity.getRomEmulatorActivityIntent(this@NetplayActivity, rom))
                    finish()
                }
            }

            MelonTheme {
                NetplayScreen(
                    romName = state.game,
                    state = state,
                    onUpdate = viewModel::update,
                    onHost = viewModel::host,
                    onJoin = viewModel::join,
                    onJoinRoom = viewModel::joinRoom,
                    onRandomRoomCode = viewModel::randomizeRoomCode,
                    onSendChat = viewModel::sendChat,
                    onStartGame = viewModel::startGame,
                    romActions = RomActions(
                        onChange = viewModel::openRomPicker,
                        onVerify = viewModel::verifyRoms,
                        onPick = viewModel::changeRom,
                        onClosePicker = viewModel::closeRomPicker,
                        onDismissNotice = viewModel::dismissNotice,
                    ),
                    onLeave = viewModel::leave,
                    onNavigateBack = {
                        viewModel.leave()
                        finish()
                    },
                )
            }
        }
    }

    private fun requestLocalNetworkPermission() {
        if (Build.VERSION.SDK_INT < 37) return
        val permission = "android.permission.ACCESS_LOCAL_NETWORK"
        if (ContextCompat.checkSelfPermission(this, permission) != PackageManager.PERMISSION_GRANTED) {
            localNetworkPermission.launch(permission)
        }
    }
}
