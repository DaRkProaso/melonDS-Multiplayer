// Netplay lobby UI: setup, connecting and room screens.
package me.magnum.melonds.ui.netplay.ui

import android.content.res.Configuration
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.Orientation
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.draggable
import androidx.compose.foundation.gestures.rememberDraggableState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.isImeVisible
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.WindowInsetsSides
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.only
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.Button
import androidx.compose.material.ButtonDefaults
import androidx.compose.material.Card
import androidx.compose.material.Checkbox
import androidx.compose.material.CircularProgressIndicator
import androidx.compose.material.DropdownMenuItem
import androidx.compose.material.ExperimentalMaterialApi
import androidx.compose.material.ExposedDropdownMenuBox
import androidx.compose.material.ExposedDropdownMenuDefaults
import androidx.compose.material.Icon
import androidx.compose.material.IconButton
import androidx.compose.material.MaterialTheme
import androidx.compose.material.OutlinedButton
import androidx.compose.material.OutlinedTextField
import androidx.compose.material.RadioButton
import androidx.compose.material.Scaffold
import androidx.compose.material.Tab
import androidx.compose.material.TabRow
import androidx.compose.material.Text
import androidx.compose.material.TopAppBar
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.Send
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.launch
import me.magnum.melonds.R
import me.magnum.melonds.ui.netplay.NetplayRoomDirectory
import me.magnum.melonds.ui.netplay.NetplayViewModel.Screen
import me.magnum.melonds.ui.netplay.NetplayViewModel.UiState
import kotlin.math.roundToInt

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun NetplayScreen(
    romName: String,
    state: UiState,
    onUpdate: ((UiState) -> UiState) -> Unit,
    onHost: () -> Unit,
    onJoin: () -> Unit,
    onJoinRoom: (NetplayRoomDirectory.Room) -> Unit,
    onRandomRoomCode: () -> Unit,
    onSendChat: (String) -> Unit,
    onStartGame: () -> Unit,
    onLeave: () -> Unit,
    onNavigateBack: () -> Unit,
) {
    val landscape = LocalConfiguration.current.orientation == Configuration.ORIENTATION_LANDSCAPE
    val typingInLandscape = landscape && WindowInsets.isImeVisible

    Scaffold(
        topBar = {
            if (!typingInLandscape) TopAppBar(
                modifier = Modifier.windowInsetsPadding(WindowInsets.safeDrawing.only(WindowInsetsSides.Top + WindowInsetsSides.Horizontal)),
                backgroundColor = MaterialTheme.colors.surface,
                elevation = 0.dp,
                title = {
                    Column {
                        Text(stringResource(R.string.netplay_title))
                        Text(romName, style = MaterialTheme.typography.caption, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                },
                navigationIcon = {
                    IconButton(onClick = onNavigateBack) {
                        Icon(Icons.AutoMirrored.Filled.ArrowBack, null)
                    }
                },
            )
        },
        backgroundColor = MaterialTheme.colors.surface,
        contentWindowInsets = WindowInsets.safeDrawing,
    ) { padding ->
        when (state.screen) {
            Screen.SETUP -> SetupContent(padding, landscape, state, onUpdate, onHost, onJoin, onJoinRoom, onRandomRoomCode)
            Screen.CONNECTING -> ConnectingContent(padding, state)
            Screen.LOBBY -> LobbyContent(padding, landscape, typingInLandscape, state, onSendChat, onStartGame, onLeave)
        }
    }
}

@Composable
private fun ColumnScope.AdaptivePair(
    landscape: Boolean,
    first: @Composable (Modifier) -> Unit,
    second: @Composable (Modifier) -> Unit,
) {
    if (landscape) {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(16.dp), verticalAlignment = Alignment.CenterVertically) {
            first(Modifier.weight(1f))
            second(Modifier.weight(1f))
        }
    } else {
        first(Modifier.fillMaxWidth())
        second(Modifier.fillMaxWidth())
    }
}

@Composable
private fun SetupContent(
    padding: PaddingValues,
    landscape: Boolean,
    state: UiState,
    onUpdate: ((UiState) -> UiState) -> Unit,
    onHost: () -> Unit,
    onJoin: () -> Unit,
    onJoinRoom: (NetplayRoomDirectory.Room) -> Unit,
    onRandomRoomCode: () -> Unit,
) {
    var tab by rememberSaveable { mutableIntStateOf(0) }

    Column(
        modifier = Modifier.fillMaxSize().padding(padding).verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        AdaptivePair(
            landscape,
            { modifier ->
                OutlinedTextField(
                    modifier = modifier,
                    value = state.name,
                    onValueChange = { value -> onUpdate { it.copy(name = value.take(10)) } },
                    label = { Text(stringResource(R.string.netplay_name)) },
                    singleLine = true,
                )
            },
            { modifier ->
                TabRow(modifier = modifier, selectedTabIndex = tab, backgroundColor = MaterialTheme.colors.surface) {
                    Tab(selected = tab == 0, onClick = { tab = 0 }, text = { Text(stringResource(R.string.netplay_host)) })
                    Tab(selected = tab == 1, onClick = { tab = 1 }, text = { Text(stringResource(R.string.netplay_join)) })
                }
            },
        )

        if (tab == 0) {
            AdaptivePair(
                landscape,
                { modifier ->
                    OutlinedTextField(
                        modifier = modifier,
                        value = state.roomName,
                        onValueChange = { value -> onUpdate { it.copy(roomName = value.take(32)) } },
                        label = { Text(stringResource(R.string.netplay_room_name)) },
                        singleLine = true,
                    )
                },
                { modifier ->
                    Row(modifier, verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                        OutlinedTextField(
                            modifier = Modifier.weight(1f),
                            value = state.roomCode,
                            onValueChange = { value ->
                                onUpdate { it.copy(roomCode = value.filter(Char::isLetterOrDigit).take(4).uppercase()) }
                            },
                            label = { Text(stringResource(R.string.netplay_room_number)) },
                            singleLine = true,
                        )
                        OutlinedButton(
                            onClick = onRandomRoomCode,
                            colors = ButtonDefaults.outlinedButtonColors(contentColor = MaterialTheme.colors.onSurface),
                        ) {
                            Text(stringResource(R.string.netplay_random).uppercase())
                        }
                    }
                },
            )
            AdaptivePair(
                landscape,
                { modifier ->
                    Row(modifier, verticalAlignment = Alignment.CenterVertically) {
                        Text(stringResource(R.string.netplay_players), fontWeight = FontWeight.Bold)
                        Spacer(Modifier.width(8.dp))
                        for (count in 2..4) {
                            RadioButton(selected = state.maxPlayers == count, onClick = { onUpdate { it.copy(maxPlayers = count) } })
                            Text(count.toString())
                            Spacer(Modifier.width(12.dp))
                        }
                    }
                },
                { modifier ->
                    OutlinedTextField(
                        modifier = modifier,
                        value = state.hostPassword,
                        onValueChange = { value -> onUpdate { it.copy(hostPassword = value) } },
                        label = { Text(stringResource(R.string.netplay_password_optional)) },
                        singleLine = true,
                    )
                },
            )
            AdaptivePair(
                landscape,
                { modifier ->
                    GameModeSelector(modifier, multiCard = state.multiCard, onSelect = { multiCard -> onUpdate { it.copy(multiCard = multiCard) } })
                },
                { modifier ->
                    Row(
                        modifier.clickable { onUpdate { it.copy(publicRoom = !it.publicRoom) } },
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Checkbox(checked = state.publicRoom, onCheckedChange = { checked -> onUpdate { it.copy(publicRoom = checked) } })
                        Text(stringResource(R.string.netplay_public_room))
                    }
                },
            )
            Button(modifier = Modifier.fillMaxWidth(), onClick = onHost) {
                Text(stringResource(R.string.netplay_create_room).uppercase())
            }
        } else {
            AdaptivePair(
                landscape,
                { modifier ->
                    OutlinedTextField(
                        modifier = modifier,
                        value = state.address,
                        onValueChange = { value -> onUpdate { it.copy(address = value.trim()) } },
                        label = { Text(stringResource(R.string.netplay_address)) },
                        singleLine = true,
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
                    )
                },
                { modifier ->
                    OutlinedTextField(
                        modifier = modifier,
                        value = state.joinPassword,
                        onValueChange = { value -> onUpdate { it.copy(joinPassword = value) } },
                        label = { Text(stringResource(R.string.netplay_password)) },
                        singleLine = true,
                    )
                },
            )
            Button(modifier = Modifier.fillMaxWidth(), onClick = onJoin) {
                Text(stringResource(R.string.netplay_join).uppercase())
            }

            Text(stringResource(R.string.netplay_public_rooms), fontWeight = FontWeight.Bold)
            if (state.rooms.isEmpty()) {
                Text(stringResource(R.string.netplay_no_rooms), style = MaterialTheme.typography.caption)
            }
            for (row in state.rooms.chunked(if (landscape) 2 else 1)) {
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    for (room in row) {
                        RoomCard(Modifier.weight(1f), room, onClick = { onJoinRoom(room) })
                    }
                    if (row.size == 1 && landscape) {
                        Spacer(Modifier.weight(1f))
                    }
                }
            }
        }

        state.error?.let {
            Text(it, color = MaterialTheme.colors.error)
        }
    }
}

@OptIn(ExperimentalMaterialApi::class)
@Composable
private fun GameModeSelector(modifier: Modifier, multiCard: Boolean, onSelect: (Boolean) -> Unit) {
    var expanded by remember { mutableStateOf(false) }
    val options = listOf(false to stringResource(R.string.netplay_mode_single), true to stringResource(R.string.netplay_mode_multi))
    ExposedDropdownMenuBox(modifier = modifier, expanded = expanded, onExpandedChange = { expanded = it }) {
        OutlinedTextField(
            modifier = Modifier.fillMaxWidth(),
            value = options.first { it.first == multiCard }.second,
            onValueChange = { },
            readOnly = true,
            singleLine = true,
            label = { Text(stringResource(R.string.netplay_mode)) },
            trailingIcon = { ExposedDropdownMenuDefaults.TrailingIcon(expanded = expanded) },
        )
        ExposedDropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
            for ((value, label) in options) {
                DropdownMenuItem(onClick = {
                    onSelect(value)
                    expanded = false
                }) {
                    Text(label)
                }
            }
        }
    }
}

@Composable
private fun RoomCard(modifier: Modifier, room: NetplayRoomDirectory.Room, onClick: () -> Unit) {
    Card(modifier = modifier.clickable(onClick = onClick)) {
        Column(Modifier.padding(12.dp)) {
            Text(room.roomName.ifBlank { room.hostName }, fontWeight = FontWeight.Bold, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(room.game, maxLines = 1, overflow = TextOverflow.Ellipsis)
            val details = buildList {
                add(room.hostName)
                add(room.roomId)
                add("${room.players}/${room.maxPlayers}")
                if (room.onLan) add(stringResource(R.string.netplay_room_lan))
                if (room.hasPassword) add(stringResource(R.string.netplay_password))
                if (room.multiCard) add(stringResource(R.string.netplay_room_multicard))
            }
            Text(details.joinToString(" · "), style = MaterialTheme.typography.caption)
        }
    }
}

@Composable
private fun ConnectingContent(padding: PaddingValues, state: UiState) {
    Column(
        modifier = Modifier.fillMaxSize().padding(padding).padding(16.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
    ) {
        CircularProgressIndicator()
        Spacer(Modifier.height(16.dp))
        Text(stringResource(if (state.isHost) R.string.netplay_creating else R.string.netplay_connecting))
    }
}

@Composable
private fun LobbyContent(
    padding: PaddingValues,
    landscape: Boolean,
    typing: Boolean,
    state: UiState,
    onSendChat: (String) -> Unit,
    onStartGame: () -> Unit,
    onLeave: () -> Unit,
) {
    var message by rememberSaveable { mutableStateOf("") }
    val chatState = rememberLazyListState()

    LaunchedEffect(state.chat.size) {
        if (state.chat.isNotEmpty()) chatState.animateScrollToItem(0)
    }

    val sendMessage = {
        onSendChat(message)
        message = ""
    }

    if (landscape) {
        Row(
            modifier = Modifier.fillMaxSize().padding(padding).padding(16.dp),
            horizontalArrangement = Arrangement.spacedBy(16.dp),
        ) {
            Column(Modifier.weight(1f).fillMaxHeight(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Column(
                    modifier = Modifier.weight(1f).fillMaxWidth().verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    RoomInfo(state, compact = true)
                    PlayerList(state)
                }
                LobbyButtons(state, onStartGame, onLeave)
            }
            Column(Modifier.weight(1f).fillMaxHeight(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                if (!typing) {
                    Text(stringResource(R.string.netplay_chat), fontWeight = FontWeight.Bold)
                }
                ChatBox(Modifier.weight(1f).fillMaxWidth(), state, chatState)
                ChatInput(message, onMessageChange = { message = it }, onSend = sendMessage)
            }
        }
    } else {
        Column(
            modifier = Modifier.fillMaxSize().padding(padding).padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            RoomInfo(state, compact = false)
            PlayerList(state)
            Text(stringResource(R.string.netplay_chat), fontWeight = FontWeight.Bold)
            ChatBox(Modifier.weight(1f).fillMaxWidth(), state, chatState)
            ChatInput(message, onMessageChange = { message = it }, onSend = sendMessage)
            LobbyButtons(state, onStartGame, onLeave)
        }
    }
}

@Composable
private fun RoomInfo(state: UiState, compact: Boolean) {
    if (state.isHost) {
        Card(modifier = Modifier.fillMaxWidth()) {
            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                val roomName = state.roomName.trim().ifEmpty { stringResource(R.string.netplay_room_name_default) }
                Text(roomName, style = MaterialTheme.typography.h6, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text(stringResource(R.string.netplay_room_code_title), style = MaterialTheme.typography.caption, fontWeight = FontWeight.Bold)
                val codeStyle = if (compact) MaterialTheme.typography.h4 else MaterialTheme.typography.h3
                Text(
                    state.hostInfo?.roomId.orEmpty(),
                    style = codeStyle.copy(fontSize = codeStyle.fontSize * 0.75f),
                    fontWeight = FontWeight.Bold,
                )
            }
        }
    }

    if (state.status.isNotEmpty()) {
        Text(state.status, style = MaterialTheme.typography.caption)
    }
}

@Composable
private fun PlayerList(state: UiState) {
    Text(stringResource(R.string.netplay_players), fontWeight = FontWeight.Bold)
    for (player in state.players) {
        val ping = if (player.pingMs >= 0) " · ${player.pingMs} ms" else ""
        Text("${player.slot + 1}. ${player.name}$ping")
    }
}

@Composable
private fun ChatBox(modifier: Modifier, state: UiState, chatState: LazyListState) {
    val shape = RoundedCornerShape(4.dp)
    Row(modifier.border(1.dp, MaterialTheme.colors.onSurface.copy(alpha = 0.12f), shape)) {
        LazyColumn(
            modifier = Modifier.weight(1f).fillMaxHeight(),
            state = chatState,
            reverseLayout = true,
            contentPadding = PaddingValues(start = 12.dp, top = 8.dp, bottom = 8.dp),
        ) {
            items(state.chat.asReversed()) { line ->
                Text(if (line.sender != null) "${line.sender}: ${line.text}" else line.text)
            }
        }
        ChatScrollbar(chatState, reversed = true, Modifier.fillMaxHeight().width(20.dp).padding(vertical = 4.dp))
    }
}

@Composable
private fun ChatScrollbar(state: LazyListState, reversed: Boolean, modifier: Modifier) {
    val metrics by remember(state) {
        derivedStateOf {
            val info = state.layoutInfo
            val visible = info.visibleItemsInfo
            val viewport = (info.viewportEndOffset - info.viewportStartOffset).toFloat()
            if (visible.isEmpty() || viewport <= 0f || (!state.canScrollForward && !state.canScrollBackward)) {
                null
            } else {
                val average = visible.sumOf { it.size }.toFloat() / visible.size
                val content = (average * info.totalItemsCount).coerceAtLeast(viewport + 1f)
                val scrolled = state.firstVisibleItemIndex * average + state.firstVisibleItemScrollOffset
                val position = when {
                    !state.canScrollForward -> 1f
                    !state.canScrollBackward -> 0f
                    else -> (scrolled / (content - viewport)).coerceIn(0f, 1f)
                }
                Triple(viewport / content, if (reversed) 1f - position else position, content - viewport)
            }
        }
    }
    val current = metrics ?: return
    val scope = rememberCoroutineScope()
    val density = LocalDensity.current
    val color = MaterialTheme.colors.onSurface

    BoxWithConstraints(modifier) {
        val trackPx = constraints.maxHeight.toFloat()
        val minThumbPx = with(density) { 32.dp.toPx() }.coerceAtMost(trackPx)
        val thumbPx = (trackPx * current.first).coerceIn(minThumbPx, trackPx)
        val travelPx = trackPx - thumbPx
        val scrollPerPixel by rememberUpdatedState(if (travelPx > 0f) current.third / travelPx else 0f)
        val itemCount by rememberUpdatedState(state.layoutInfo.totalItemsCount)

        Box(
            Modifier
                .fillMaxSize()
                .draggable(
                    orientation = Orientation.Vertical,
                    state = rememberDraggableState { delta -> state.dispatchRawDelta((if (reversed) -delta else delta) * scrollPerPixel) },
                )
                .pointerInput(state) {
                    detectTapGestures { tap ->
                        val fromTop = tap.y / size.height
                        val fraction = if (reversed) 1f - fromTop else fromTop
                        val target = (fraction * (itemCount - 1)).roundToInt().coerceIn(0, (itemCount - 1).coerceAtLeast(0))
                        scope.launch { state.animateScrollToItem(target) }
                    }
                },
        ) {
            Box(
                Modifier
                    .align(Alignment.TopCenter)
                    .fillMaxHeight()
                    .width(4.dp)
                    .background(color.copy(alpha = 0.08f), RoundedCornerShape(2.dp)),
            )
            Box(
                Modifier
                    .align(Alignment.TopCenter)
                    .offset { IntOffset(0, (travelPx * current.second).roundToInt()) }
                    .width(4.dp)
                    .height(with(density) { thumbPx.toDp() })
                    .background(color.copy(alpha = 0.5f), RoundedCornerShape(2.dp)),
            )
        }
    }
}

@Composable
private fun ChatInput(message: String, onMessageChange: (String) -> Unit, onSend: () -> Unit) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        OutlinedTextField(
            modifier = Modifier.weight(1f),
            value = message,
            onValueChange = { onMessageChange(it.take(160)) },
            placeholder = { Text(stringResource(R.string.netplay_chat_hint)) },
            singleLine = true,
            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Send),
            keyboardActions = KeyboardActions(onSend = { onSend() }),
        )
        IconButton(onClick = onSend) {
            Icon(Icons.AutoMirrored.Filled.Send, null)
        }
    }
}

@Composable
private fun LobbyButtons(state: UiState, onStartGame: () -> Unit, onLeave: () -> Unit) {
    Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        OutlinedButton(
            modifier = Modifier.weight(1f),
            onClick = onLeave,
            colors = ButtonDefaults.outlinedButtonColors(contentColor = MaterialTheme.colors.onSurface),
        ) {
            Text(stringResource(R.string.netplay_leave).uppercase())
        }
        if (state.isHost) {
            Button(
                modifier = Modifier.weight(1f),
                enabled = state.players.size >= 2,
                onClick = onStartGame,
                colors = ButtonDefaults.buttonColors(backgroundColor = MaterialTheme.colors.secondary),
            ) {
                Text(stringResource(R.string.netplay_start).uppercase())
            }
        } else {
            Row(Modifier.weight(1f), verticalAlignment = Alignment.CenterVertically) {
                CircularProgressIndicator(Modifier.size(20.dp), strokeWidth = 2.dp)
                Spacer(Modifier.width(8.dp))
                Text(stringResource(R.string.netplay_waiting_host), style = MaterialTheme.typography.caption)
            }
        }
    }
}
