package org.androidsdr.app.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.DialogProperties
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.androidsdr.app.Legal
import org.androidsdr.app.R

/** Over everything the first time. The only ways out are to accept it or to leave. */
@Composable
fun LegalNotice(onAccept: () -> Unit, onLeave: () -> Unit) {
    val accepted by Legal.accepted.collectAsStateWithLifecycle()
    if (accepted) return
    MaterialTheme(colorScheme = Colors) {
        AlertDialog({}, properties = DialogProperties(dismissOnBackPress = false, dismissOnClickOutside = false), title = { Text(stringResource(R.string.legal_title)) }, text = { LegalText() },
            confirmButton = { Button({ Legal.accept(); onAccept() }, Modifier.testTag("legal_accept")) { Text(stringResource(R.string.legal_accept)) } },
            dismissButton = { TextButton(onLeave) { Text(stringResource(R.string.legal_leave)) } })
    }
}

@Composable
private fun LegalText() = Column(Modifier.verticalScroll(rememberScrollState()), Arrangement.spacedBy(10.dp)) {
    Text(stringResource(R.string.legal_law))
    Text(stringResource(R.string.legal_private))
    Text(stringResource(R.string.legal_you))
}

/** To read it again, from the settings. */
@Composable
fun LegalAgain(close: () -> Unit) =
    AlertDialog(close, title = { Text(stringResource(R.string.legal_title)) }, text = { LegalText() }, confirmButton = { TextButton(close) { Text(stringResource(R.string.accept)) } })
