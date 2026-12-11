// Room discovery compatible with the PC lobby: LAN beacons and the lobby server.
package me.magnum.melonds.ui.netplay

import android.content.Context
import android.net.wifi.WifiManager
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.HttpURLConnection
import java.net.Inet4Address
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.SocketTimeoutException
import java.net.URL
import java.net.URLEncoder

class NetplayRoomDirectory(private val context: Context) {

    companion object {
        const val LOBBY_URL = "http://92.5.184.40:8787"
        const val LAN_PORT = 7091
        private const val PRIVATE_PREFIX = "__priv__:"
        private const val ROOM_TIMEOUT_MS = 10_000L
    }

    data class Room(
        val roomId: String,
        val roomName: String,
        val isPrivate: Boolean,
        val hostName: String,
        val game: String,
        val romHash: String,
        val address: String,
        val port: Int,
        val players: Int,
        val maxPlayers: Int,
        val hasPassword: Boolean,
        val multiCard: Boolean,
        val onLan: Boolean,
        val lastSeenMs: Long,
    )

    private val rooms = mutableMapOf<String, Room>()
    private val _roomList = MutableStateFlow<List<Room>>(emptyList())
    val roomList: StateFlow<List<Room>> = _roomList.asStateFlow()

    private var discoveryJob: Job? = null

    fun startDiscovery(scope: CoroutineScope) {
        if (discoveryJob?.isActive == true) return
        discoveryJob = scope.launch(Dispatchers.IO) {
            launch { listenLan() }
            while (isActive) {
                fetchServerRooms()
                delay(3000)
            }
        }
    }

    fun stopDiscovery() {
        discoveryJob?.cancel()
        discoveryJob = null
    }

    suspend fun findRoom(roomId: String): Room? {
        val id = roomId.trim().uppercase()
        synchronized(rooms) { rooms[id]?.takeIf { it.onLan } }?.let { return it }
        fetchServerRooms()
        return synchronized(rooms) { rooms[id] }
    }

    private suspend fun listenLan() {
        val wifi = context.applicationContext.getSystemService(WifiManager::class.java)
        val lock = runCatching { wifi.createMulticastLock("melonDS-netplay").apply { setReferenceCounted(false); acquire() } }.getOrNull()
        try {
            DatagramSocket(null).use { socket ->
                socket.reuseAddress = true
                socket.broadcast = true
                socket.bind(InetSocketAddress(LAN_PORT))
                socket.soTimeout = 500
                val buffer = ByteArray(4096)
                while (currentCoroutineContext().isActive) {
                    try {
                        val packet = DatagramPacket(buffer, buffer.size)
                        socket.receive(packet)
                        val json = runCatching { JSONObject(String(packet.data, 0, packet.length)) }.getOrNull() ?: continue
                        parseRoom(json, packet.address.hostAddress ?: continue, lan = true)?.let { putRoom(it) }
                    } catch (_: SocketTimeoutException) {
                    }
                    expireRooms()
                }
            }
        } catch (_: Exception) {
        } finally {
            runCatching { lock?.release() }
        }
    }

    private suspend fun fetchServerRooms() = withContext(Dispatchers.IO) {
        val body = httpGet("$LOBBY_URL/rooms") ?: return@withContext
        val array = runCatching {
            if (body.trimStart().startsWith("[")) JSONArray(body) else JSONObject(body).optJSONArray("rooms")
        }.getOrNull() ?: return@withContext
        for (i in 0 until array.length()) {
            val json = array.optJSONObject(i) ?: continue
            val room = parseRoom(json, json.optString("addr"), lan = false) ?: continue
            synchronized(rooms) {
                val known = rooms[room.roomId]
                if (known != null && known.onLan && room.lastSeenMs - known.lastSeenMs < ROOM_TIMEOUT_MS) {
                    rooms[room.roomId] = known.copy(players = room.players)
                } else {
                    rooms[room.roomId] = room
                }
            }
        }
        expireRooms()
    }

    private fun parseRoom(json: JSONObject, address: String, lan: Boolean): Room? {
        if (lan && json.optString("proto") != "melonDS-Netplay") return null
        val roomId = json.optString("roomId").uppercase()
        val players = json.optInt("players", 1)
        if (roomId.isEmpty()) return null
        if (players <= 0) {
            synchronized(rooms) { rooms.remove(roomId) }
            return null
        }
        val rawName = json.optString("roomName")
        val isPrivate = rawName.startsWith(PRIVATE_PREFIX)
        return Room(
            roomId = roomId,
            roomName = rawName.removePrefix(PRIVATE_PREFIX),
            isPrivate = isPrivate,
            hostName = json.optString("hostName", "Host"),
            game = json.optString("game"),
            romHash = json.optString("romHash"),
            address = address,
            port = if (lan) json.optInt("localPort", 7090) else json.optInt("port", 7090),
            players = players,
            maxPlayers = json.optInt("maxPlayers", 4),
            hasPassword = json.optBoolean("hasPassword", false),
            multiCard = json.optBoolean("multiCard", false),
            onLan = lan,
            lastSeenMs = System.currentTimeMillis(),
        )
    }

    private fun putRoom(room: Room) {
        synchronized(rooms) { rooms[room.roomId] = room }
        publish()
    }

    private fun expireRooms() {
        val now = System.currentTimeMillis()
        synchronized(rooms) { rooms.values.removeAll { now - it.lastSeenMs > ROOM_TIMEOUT_MS } }
        publish()
    }

    private fun publish() {
        _roomList.value = synchronized(rooms) {
            rooms.values.filter { !it.isPrivate }.sortedWith(compareByDescending<Room> { it.onLan }.thenBy { it.hostName })
        }
    }

    suspend fun registerPunch(roomId: String, ip: String, port: Int) = withContext(Dispatchers.IO) {
        val json = JSONObject().put("roomId", roomId).put("ip", ip).put("port", port)
        httpPost("$LOBBY_URL/punch", json.toString())
    }

    fun buildAnnouncement(
        roomId: String, roomName: String, isPublic: Boolean, hostName: String, game: String, romHash: String,
        multiCard: Boolean, publicIp: String, publicPort: Int, localPort: Int, players: Int, maxPlayers: Int, hasPassword: Boolean,
    ): JSONObject {
        return JSONObject()
            .put("proto", "melonDS-Netplay")
            .put("roomId", roomId)
            .put("roomName", if (isPublic) roomName else PRIVATE_PREFIX + roomName)
            .put("hostName", hostName)
            .put("game", game)
            .put("romHash", romHash)
            .put("multiCard", multiCard)
            .put("addr", publicIp)
            .put("port", publicPort)
            .put("localPort", localPort)
            .put("players", players)
            .put("maxPlayers", maxPlayers)
            .put("hasPassword", hasPassword)
    }

    suspend fun sendBeacon(announcement: JSONObject) = withContext(Dispatchers.IO) {
        val payload = announcement.toString().toByteArray()
        runCatching {
            DatagramSocket().use { socket ->
                socket.broadcast = true
                val targets = mutableSetOf<InetAddress>(InetAddress.getByName("255.255.255.255"))
                NetworkInterface.getNetworkInterfaces().toList()
                    .filter { it.isUp && !it.isLoopback }
                    .flatMap { it.interfaceAddresses }
                    .filter { it.address is Inet4Address && it.broadcast != null }
                    .forEach { targets += it.broadcast }
                for (target in targets) {
                    runCatching { socket.send(DatagramPacket(payload, payload.size, target, LAN_PORT)) }
                }
            }
        }
    }

    suspend fun announce(announcement: JSONObject, closing: Boolean) = withContext(Dispatchers.IO) {
        val json = if (closing) JSONObject(announcement.toString()).put("players", 0) else announcement
        httpPost("$LOBBY_URL/" + if (closing) "close" else "announce", json.toString())
    }

    suspend fun fetchPunches(roomId: String): List<Pair<String, Int>> = withContext(Dispatchers.IO) {
        val body = httpGet("$LOBBY_URL/punches?roomId=" + URLEncoder.encode(roomId, "UTF-8")) ?: return@withContext emptyList()
        val peers = runCatching { JSONObject(body).optJSONArray("peers") }.getOrNull() ?: return@withContext emptyList()
        (0 until peers.length()).mapNotNull { i ->
            val peer = peers.optJSONObject(i) ?: return@mapNotNull null
            val ip = peer.optString("ip")
            val port = peer.optInt("port", 0)
            if (ip.isEmpty() || port !in 1..65535) null else ip to port
        }
    }

    private fun httpGet(url: String): String? = runCatching {
        val connection = URL(url).openConnection() as HttpURLConnection
        connection.connectTimeout = 2500
        connection.readTimeout = 2500
        try {
            if (connection.responseCode !in 200..299) null else connection.inputStream.bufferedReader().readText()
        } finally {
            connection.disconnect()
        }
    }.getOrNull()

    private fun httpPost(url: String, body: String): Boolean = runCatching {
        val connection = URL(url).openConnection() as HttpURLConnection
        connection.connectTimeout = 2500
        connection.readTimeout = 2500
        connection.requestMethod = "POST"
        connection.doOutput = true
        connection.setRequestProperty("Content-Type", "application/json")
        try {
            connection.outputStream.use { it.write(body.toByteArray()) }
            connection.responseCode in 200..299
        } finally {
            connection.disconnect()
        }
    }.getOrDefault(false)
}
