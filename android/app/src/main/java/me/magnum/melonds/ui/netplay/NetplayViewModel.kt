// Netplay lobby logic: hosting, joining by room code, announcing the room and starting the game.
package me.magnum.melonds.ui.netplay

import android.content.Context
import androidx.core.content.edit
import androidx.documentfile.provider.DocumentFile
import androidx.lifecycle.SavedStateHandle
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import dagger.hilt.android.lifecycle.HiltViewModel
import dagger.hilt.android.qualifiers.ApplicationContext
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import me.magnum.melonds.MelonNetplay
import me.magnum.melonds.R
import me.magnum.melonds.common.romprocessors.RomFileProcessorFactory
import me.magnum.melonds.domain.model.rom.Rom
import me.magnum.melonds.domain.repositories.RomsRepository
import me.magnum.melonds.domain.repositories.SettingsRepository
import me.magnum.melonds.impl.emulator.SramProvider
import me.magnum.melonds.parcelables.RomParcelable
import org.json.JSONObject
import java.io.File
import javax.inject.Inject

private fun randomRoomCode(): String = (1000..9999).random().toString()

@HiltViewModel
class NetplayViewModel @Inject constructor(
    savedStateHandle: SavedStateHandle,
    private val settingsRepository: SettingsRepository,
    private val sramProvider: SramProvider,
    private val romFileProcessorFactory: RomFileProcessorFactory,
    private val romsRepository: RomsRepository,
    @ApplicationContext private val context: Context,
) : ViewModel() {

    val rom: Rom = savedStateHandle.get<RomParcelable>(NetplayActivity.KEY_ROM)!!.rom

    enum class Screen { SETUP, CONNECTING, LOBBY }

    data class ChatLine(val sender: String?, val text: String)

    data class UiState(
        val screen: Screen = Screen.SETUP,
        val name: String = "",
        val roomName: String = "",
        val maxPlayers: Int = 2,
        val hostPassword: String = "",
        val multiCard: Boolean = false,
        val roomCode: String = randomRoomCode(),
        val address: String = "",
        val joinPassword: String = "",
        val error: String? = null,
        val isHost: Boolean = false,
        val status: String = "",
        val players: List<MelonNetplay.Player> = emptyList(),
        val hostInfo: MelonNetplay.HostInfo? = null,
        val chat: List<ChatLine> = emptyList(),
        val publicRoom: Boolean = false,
        val rooms: List<NetplayRoomDirectory.Room> = emptyList(),
    )

    private val prefs = context.getSharedPreferences("netplay", Context.MODE_PRIVATE)
    private val _state = MutableStateFlow(
        UiState(
            name = prefs.getString("name", "") ?: "",
            roomName = prefs.getString("roomName", null) ?: context.getString(R.string.netplay_room_name_default),
            maxPlayers = prefs.getInt("maxPlayers", 2),
            multiCard = prefs.getBoolean("multiCard", false),
            address = prefs.getString("address", "") ?: "",
            publicRoom = prefs.getBoolean("publicRoom", false),
        )
    )
    val state: StateFlow<UiState> = _state.asStateFlow()

    private val _launchGame = MutableSharedFlow<Rom>(extraBufferCapacity = 1)
    val launchGame: SharedFlow<Rom> = _launchGame.asSharedFlow()

    private var pollJob: Job? = null
    private var announceJob: Job? = null
    private var lastAnnouncement: JSONObject? = null
    private var gameLaunched = false

    private val directory = NetplayRoomDirectory(context)

    init {
        directory.startDiscovery(viewModelScope)
        viewModelScope.launch {
            directory.roomList.collect { rooms -> _state.update { it.copy(rooms = rooms) } }
        }
        if (_state.value.name.isEmpty()) {
            viewModelScope.launch {
                val nickname = settingsRepository.getEmulatorConfiguration().firmwareConfiguration.nickname
                _state.update { it.copy(name = nickname.take(10)) }
            }
        }
    }

    fun update(transform: (UiState) -> UiState) = _state.update { transform(it).copy(error = null) }

    fun host() = start(host = true)

    fun randomizeRoomCode() = _state.update { it.copy(roomCode = randomRoomCode(), error = null) }

    fun join() = start(host = false)

    fun joinRoom(room: NetplayRoomDirectory.Room) {
        _state.update { it.copy(address = room.roomId, error = null) }
        start(host = false)
    }

    private fun start(host: Boolean) {
        val s = _state.value
        if (s.name.isBlank()) {
            _state.update { it.copy(error = context.getString(R.string.netplay_error_name)) }
            return
        }
        if (!host && s.address.isBlank()) {
            _state.update { it.copy(error = context.getString(R.string.netplay_error_address)) }
            return
        }
        prefs.edit {
            putString("name", s.name.trim())
            if (host) putString("roomName", s.roomName.trim())
            putInt("maxPlayers", s.maxPlayers)
            putBoolean("multiCard", s.multiCard)
            putString("address", s.address.trim())
            putBoolean("publicRoom", s.publicRoom)
        }
        _state.update { it.copy(screen = Screen.CONNECTING, isHost = host, error = null, chat = emptyList(), status = "") }

        viewModelScope.launch {
            val error = withContext(Dispatchers.IO) {
                val files = buildFiles() ?: return@withContext context.getString(R.string.netplay_error_bios)
                val logPath = File(context.filesDir, "netplay.log").absolutePath
                val result = if (host) {
                    MelonNetplay.startHost(files, s.name.trim(), logPath, MelonNetplay.DEFAULT_PORT,
                        s.maxPlayers, s.hostPassword, s.multiCard, s.roomCode.trim().uppercase())
                } else {
                    val target = s.address.trim()
                    val isRoomId = target.length <= 4 && !target.contains('.') && !target.contains(':')
                    if (isRoomId) {
                        val room = directory.findRoom(target)
                            ?: return@withContext context.getString(R.string.netplay_error_room_not_found, target.uppercase())
                        var localPort = 0
                        if (!room.onLan) {
                            MelonNetplay.discoverPublicEndpoint()?.let { endpoint ->
                                directory.registerPunch(room.roomId, endpoint.ip, endpoint.port)
                                localPort = endpoint.localPort
                            }
                        }
                        MelonNetplay.startClient(files, s.name.trim(), logPath, room.address, room.port, s.joinPassword, localPort)
                    } else {
                        val portSeparator = target.lastIndexOf(':')
                        val port = if (portSeparator > 0) target.substring(portSeparator + 1).toIntOrNull() else null
                        val address = if (port != null) target.substring(0, portSeparator) else target
                        MelonNetplay.startClient(files, s.name.trim(), logPath, address, port ?: MelonNetplay.DEFAULT_PORT, s.joinPassword)
                    }
                }
                result?.let { describeStartError(it) }
            }
            if (error != null) {
                _state.update { it.copy(screen = Screen.SETUP, error = error) }
            } else {
                _state.update { it.copy(screen = Screen.LOBBY) }
                startPolling()
                if (host) startAnnouncing()
            }
        }
    }

    private suspend fun buildFiles(): MelonNetplay.Files? {
        val configuration = settingsRepository.getEmulatorConfiguration()
        val bios7 = configuration.dsBios7Uri ?: return null
        val bios9 = configuration.dsBios9Uri ?: return null
        val firmware = configuration.dsFirmwareUri ?: return null

        val romDocument = DocumentFile.fromSingleUri(context, rom.uri) ?: return null
        val romUri = romFileProcessorFactory.getFileRomProcessorForDocument(romDocument)?.getRealRomUri(rom) ?: return null
        val sramUri = runCatching { sramProvider.getSramForRom(rom) }.getOrNull()
        return MelonNetplay.Files(romUri.toString(), rom.fileName, sramUri?.toString(), bios7.toString(), bios9.toString(), firmware.toString())
    }

    private fun describeStartError(error: String): String {
        return when (error) {
            MelonNetplay.StartError.BIOS.name -> context.getString(R.string.netplay_error_bios)
            MelonNetplay.StartError.FIRMWARE.name -> context.getString(R.string.netplay_error_firmware)
            MelonNetplay.StartError.ROM.name -> context.getString(R.string.netplay_error_rom)
            else -> error
        }
    }

    private fun startPolling() {
        pollJob?.cancel()
        pollJob = viewModelScope.launch {
            while (isActive) {
                val events = MelonNetplay.pollEvents()
                var error: String? = null
                val newChat = mutableListOf<ChatLine>()
                var status: String? = null
                for (event in events) {
                    when (event.type) {
                        MelonNetplay.Event.Type.STATUS -> status = translateStatus(event.text)
                        MelonNetplay.Event.Type.CHAT -> newChat += ChatLine(event.sender, event.text)
                        MelonNetplay.Event.Type.ERROR -> error = translateError(event.text)
                        else -> Unit
                    }
                }

                val phase = MelonNetplay.phase()
                if (phase == MelonNetplay.Phase.STARTED && !gameLaunched) {
                    stopAnnouncing()
                    _state.update { it.copy(status = context.getString(R.string.netplay_status_loading)) }
                    val missing = withContext(Dispatchers.IO) { findOtherVersionRoms() }
                    if (missing != null) {
                        MelonNetplay.stop()
                        _state.update { it.copy(screen = Screen.SETUP, error = missing, players = emptyList()) }
                        return@launch
                    }
                    gameLaunched = true
                    _launchGame.tryEmit(rom)
                    return@launch
                }
                if (error != null || phase == MelonNetplay.Phase.ENDED || phase == MelonNetplay.Phase.IDLE) {
                    stopAnnouncing()
                    MelonNetplay.stop()
                    _state.update {
                        it.copy(screen = Screen.SETUP, error = error ?: context.getString(R.string.netplay_error_closed), players = emptyList())
                    }
                    return@launch
                }

                _state.update {
                    it.copy(
                        players = MelonNetplay.roster().filter { p -> p.connected },
                        hostInfo = if (it.isHost) MelonNetplay.hostInfo() else null,
                        status = status ?: it.status,
                        chat = (it.chat + newChat).takeLast(100),
                    )
                }
                delay(100)
            }
        }
    }

    private suspend fun findOtherVersionRoms(): String? {
        val info = MelonNetplay.gameInfo()
        if (!info.multiCard) return null
        val ownHash = MelonNetplay.romHash()
        val slots = MelonNetplay.gameRoms()
        val needed = slots.withIndex().filter { (slot, rom) -> slot != info.localSlot && rom.first.isNotEmpty() && rom.first != ownHash }
        if (needed.isEmpty()) return null

        val candidates = romsRepository.getRoms().first().filter { !it.isDsiWareTitle }
        val hashes = mutableMapOf<String, String>()
        for ((slot, wanted) in needed) {
            val (wantedHash, wantedName) = wanted
            val ordered = candidates.sortedBy { if (it.fileName.equals(wantedName, ignoreCase = true)) 0 else 1 }
            var found: String? = null
            for (candidate in ordered) {
                val document = DocumentFile.fromSingleUri(context, candidate.uri) ?: continue
                val path = romFileProcessorFactory.getFileRomProcessorForDocument(document)?.getRealRomUri(candidate)?.toString() ?: continue
                val hash = hashes.getOrPut(path) { MelonNetplay.hashFile(path) }
                if (hash == wantedHash) {
                    found = path
                    break
                }
            }
            if (found == null) {
                return context.getString(R.string.netplay_error_missing_version, MelonNetplay.playerName(slot), wantedName)
            }
            MelonNetplay.setSlotRom(slot, found)
        }
        return null
    }

    private fun translateStatus(text: String): String {
        val waiting = Regex("Connected as Player (\\d+) - Waiting for host to start.*").matchEntire(text)
        return when {
            waiting != null -> context.getString(R.string.netplay_status_waiting, waiting.groupValues[1].toInt())
            text.startsWith("Loading game") -> context.getString(R.string.netplay_status_loading)
            text.startsWith("At least 2 players") -> context.getString(R.string.netplay_status_need_players)
            text.startsWith("Connected, verifying") -> context.getString(R.string.netplay_status_verifying)
            text.startsWith("Connecting to host") -> context.getString(R.string.netplay_connecting)
            else -> text
        }
    }

    private fun translateError(text: String): String {
        return when {
            text.startsWith("Could not reach host") -> context.getString(R.string.netplay_error_unreachable)
            text.startsWith("Disconnected from host") -> context.getString(R.string.netplay_error_disconnected)
            else -> text
        }
    }

    fun sendChat(text: String) {
        val message = text.trim()
        if (message.isEmpty()) return
        MelonNetplay.sendChat(message)
    }

    fun startGame() {
        if (MelonNetplay.connectedCount() >= 2) MelonNetplay.requestStart()
    }

    fun leave() {
        pollJob?.cancel()
        stopAnnouncing()
        if (!gameLaunched) MelonNetplay.stop()
        _state.update { it.copy(screen = Screen.SETUP, players = emptyList(), chat = emptyList(), status = "") }
    }

    override fun onCleared() {
        if (!gameLaunched) MelonNetplay.stop()
        stopAnnouncing()
        directory.stopDiscovery()
    }

    private fun startAnnouncing() {
        announceJob?.cancel()
        announceJob = viewModelScope.launch {
            var tick = 0
            var lastEndpoint = ""
            val game = rom.fileName.substringBeforeLast('.')
            while (isActive) {
                val s = _state.value
                val info = MelonNetplay.hostInfo()
                val connected = MelonNetplay.connectedCount()
                val maxPlayers = MelonNetplay.maxPlayers()
                val announcement = directory.buildAnnouncement(
                    roomId = info.roomId, roomName = s.roomName.trim().ifEmpty { context.getString(R.string.netplay_room_name_default) }, isPublic = s.publicRoom, hostName = s.name.trim(), game = game,
                    romHash = MelonNetplay.romHash(), multiCard = s.multiCard, publicIp = info.publicIp, publicPort = info.publicPort ?: 0,
                    localPort = MelonNetplay.DEFAULT_PORT, players = connected, maxPlayers = maxPlayers,
                    hasPassword = s.hostPassword.isNotEmpty(),
                )
                lastAnnouncement = announcement
                directory.sendBeacon(announcement)
                val endpoint = "${info.publicIp}:${info.publicPort}"
                if (tick % 50 == 0 || endpoint != lastEndpoint) {
                    directory.announce(announcement, closing = false)
                    lastEndpoint = endpoint
                }
                if (connected < maxPlayers) {
                    for ((ip, port) in directory.fetchPunches(info.roomId)) MelonNetplay.addPunchTarget(ip, port)
                }
                tick++
                delay(500)
            }
        }
    }

    private fun stopAnnouncing() {
        announceJob?.cancel()
        announceJob = null
        val announcement = lastAnnouncement ?: return
        lastAnnouncement = null
        CoroutineScope(Dispatchers.IO).launch { directory.announce(announcement, closing = true) }
    }
}
