// Kotlin API of the netplay session (native code in cpp/netplay).
package me.magnum.melonds

object MelonNetplay {

    enum class Phase { IDLE, LOBBY, STARTED, ENDED }

    data class Event(val type: Type, val value: Int, val sender: String, val text: String) {
        enum class Type { STATUS, ROSTER, CHAT, CHAT_MEDIA, PUBLIC_ENDPOINT, LOBBY_STARTED, ERROR, PEER_LOST, DESYNC, ROM_STATE, ROM_VERIFY, START_BLOCKED }
    }

    data class Player(val slot: Int, val connected: Boolean, val name: String, val pingMs: Int)

    enum class RomStatus { UNKNOWN, CHECKING, OK, BAD, NO_ANSWER, LEGACY }

    data class RoomRom(val hash: String, val size: Long, val status: RomStatus, val have: Int, val name: String)

    data class HostInfo(val roomId: String, val publicIp: String, val publicPort: Int?, val roomCode: String)

    data class GameInfo(val players: Int, val localSlot: Int, val delay: Int, val jit: Boolean, val multiCard: Boolean)

    data class Files(
        val romPath: String,
        val romName: String,
        val savePath: String?,
        val bios7Path: String,
        val bios9Path: String,
        val firmwarePath: String,
    )

    enum class StartError { BIOS, FIRMWARE, ROM }

    const val DEFAULT_PORT = 7090

    fun startHost(files: Files, name: String, logPath: String, port: Int, maxPlayers: Int, password: String, multiCard: Boolean, roomId: String): String? {
        return nativeStartHost(files.romPath, files.romName, files.savePath, files.bios7Path, files.bios9Path, files.firmwarePath,
            name, logPath, port, maxPlayers, password, multiCard, roomId).ifEmpty { null }
    }

    fun startClient(files: Files, name: String, logPath: String, address: String, port: Int, password: String, localPort: Int = 0): String? {
        return nativeStartClient(files.romPath, files.romName, files.savePath, files.bios7Path, files.bios9Path, files.firmwarePath,
            name, logPath, address, port, password, localPort).ifEmpty { null }
    }

    data class PublicEndpoint(val ip: String, val port: Int, val localPort: Int)

    fun discoverPublicEndpoint(): PublicEndpoint? {
        val v = nativeDiscoverPublicEndpoint()
        if (v.size < 3) return null
        return PublicEndpoint(v[0], v[1].toIntOrNull() ?: return null, v[2].toIntOrNull() ?: return null)
    }

    fun addPunchTarget(ip: String, port: Int) = nativeAddPunchTarget(ip, port)

    fun romHash(): String = nativeRomHash()

    fun gameRoms(): List<Pair<String, String>> = nativeGameRoms().map { entry ->
        val parts = entry.split('\u001F', limit = 2)
        parts[0] to parts.getOrElse(1) { "" }
    }

    fun hashFile(path: String): String = nativeHashFile(path)

    fun setSlotRom(slot: Int, path: String) = nativeSetSlotRom(slot, path)

    fun pollEvents(): List<Event> {
        return nativePollEvents().mapNotNull { entry ->
            val parts = entry.split('\u001F', limit = 4)
            val type = Event.Type.entries.getOrNull(parts.getOrNull(0)?.toIntOrNull() ?: -1) ?: return@mapNotNull null
            Event(type, parts.getOrNull(1)?.toIntOrNull() ?: 0, parts.getOrElse(2) { "" }, parts.getOrElse(3) { "" })
        }
    }

    fun roster(): List<Player> {
        return nativeRoster().mapIndexed { slot, entry ->
            val parts = entry.split('\u001F', limit = 3)
            Player(slot, parts.getOrNull(0) == "1", parts.getOrElse(1) { "" }, parts.getOrNull(2)?.toIntOrNull() ?: -1)
        }
    }

    fun roms(): List<RoomRom> {
        return nativeRoms().map { entry ->
            val parts = entry.split('\u001F', limit = 5)
            RoomRom(
                hash = parts[0],
                size = parts.getOrNull(1)?.toLongOrNull() ?: 0,
                status = RomStatus.entries.getOrElse(parts.getOrNull(2)?.toIntOrNull() ?: 0) { RomStatus.UNKNOWN },
                have = parts.getOrNull(3)?.toIntOrNull() ?: 0,
                name = parts.getOrElse(4) { "" },
            )
        }
    }

    fun hostInfo(): HostInfo {
        val v = nativeHostInfo()
        return HostInfo(v.getOrElse(0) { "" }, v.getOrElse(1) { "" }, v.getOrNull(2)?.toIntOrNull(), v.getOrElse(3) { "" })
    }

    fun gameInfo(): GameInfo {
        val v = nativeGameInfo()
        return GameInfo(v[0], v[1], v[2], v[3] != 0, v[4] != 0)
    }

    fun phase(): Phase = Phase.entries.getOrElse(nativePhase()) { Phase.IDLE }
    fun isHost(): Boolean = nativeIsHost()
    fun maxPlayers(): Int = nativeMaxPlayers()
    fun connectedCount(): Int = nativeConnectedCount()
    fun requestStart() = nativeRequestStart()
    fun romLobby(): Boolean = nativeRomLobby()
    fun lobbyMultiCard(): Boolean = nativeLobbyMultiCard()
    fun localSlot(): Int = nativeLocalSlot()
    fun requestVerify() = nativeRequestVerify()
    fun reportRoms(id: Int, have: Int) = nativeReportRoms(id, have)
    fun changeRom(romPath: String, romName: String, savePath: String?): Boolean = nativeChangeRom(romPath, romName, savePath)
    fun sendChat(text: String) = nativeSendChat(text)
    fun stop() = nativeStop()
    fun isGameActive(): Boolean = nativeIsGameActive()
    fun statusText(): String = nativeStatusText()
    fun playerName(slot: Int): String = nativePlayerName(slot)
    fun consumeLagSlot(): Int = nativeConsumeLagSlot()
    fun desyncCount(): Int = nativeDesyncCount()
    fun isAborted(): Boolean = nativeAborted()
    fun setMicHeld(held: Boolean) = nativeSetMicHeld(held)

    private external fun nativeStartHost(romPath: String, romName: String, savePath: String?, bios7: String, bios9: String, firmware: String,
                                         name: String, logPath: String, port: Int, maxPlayers: Int, password: String, multiCard: Boolean, roomId: String): String
    private external fun nativeStartClient(romPath: String, romName: String, savePath: String?, bios7: String, bios9: String, firmware: String,
                                           name: String, logPath: String, address: String, port: Int, password: String, localPort: Int): String
    private external fun nativePollEvents(): Array<String>
    private external fun nativeRoster(): Array<String>
    private external fun nativeHostInfo(): Array<String>
    private external fun nativePhase(): Int
    private external fun nativeIsHost(): Boolean
    private external fun nativeMaxPlayers(): Int
    private external fun nativeConnectedCount(): Int
    private external fun nativeRequestStart()
    private external fun nativeRomLobby(): Boolean
    private external fun nativeLobbyMultiCard(): Boolean
    private external fun nativeLocalSlot(): Int
    private external fun nativeRoms(): Array<String>
    private external fun nativeRequestVerify()
    private external fun nativeReportRoms(id: Int, have: Int)
    private external fun nativeChangeRom(romPath: String, romName: String, savePath: String?): Boolean
    private external fun nativeSendChat(text: String)
    private external fun nativeStop()
    private external fun nativeIsGameActive(): Boolean
    private external fun nativeStatusText(): String
    private external fun nativeGameInfo(): IntArray
    private external fun nativePlayerName(slot: Int): String
    private external fun nativeConsumeLagSlot(): Int
    private external fun nativeDesyncCount(): Int
    private external fun nativeAborted(): Boolean
    private external fun nativeSetMicHeld(held: Boolean)
    private external fun nativeDiscoverPublicEndpoint(): Array<String>
    private external fun nativeAddPunchTarget(ip: String, port: Int)
    private external fun nativeRomHash(): String
    private external fun nativeGameRoms(): Array<String>
    private external fun nativeHashFile(path: String): String
    private external fun nativeSetSlotRom(slot: Int, path: String)
}
