package org.lizardapps.sdr.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import kotlinx.coroutines.launch
import org.lizardapps.sdr.AppId
import org.lizardapps.sdr.Feeds
import org.lizardapps.sdr.MapExport
import org.lizardapps.sdr.Packet
import org.lizardapps.sdr.R
import org.lizardapps.sdr.Share
import org.lizardapps.sdr.Target

/** What can be done with the whole map. [targets]: only what this phone received. */
@Composable
fun MapMenu(app: AppId, targets: List<Target>, packets: List<Packet>, placed: Boolean, fit: () -> Unit, modifier: Modifier) = Box(modifier) {
    var open by remember { mutableStateOf(false) }
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val name = "lizardsdr-" + app.name.lowercase()

    @Composable
    fun item(label: Int, enabled: Boolean = true, action: () -> Unit) =
        DropdownMenuItem({ Text(stringResource(label)) }, { open = false; action() }, enabled = enabled)

    fun share(file: String, type: String, text: () -> String) {
        val content = text()
        scope.launch { Share.send(context, file, type) { it.writeText(content) } }
    }

    TextButton({ open = true }, Modifier.testTag("map menu")) { Text("⋮") }
    DropdownMenu(open, { open = false }) {
        item(R.string.map_fit, action = fit)
        item(R.string.map_export_csv, targets.isNotEmpty()) { share("$name.csv", "text/csv") { MapExport.csv(targets) } }
        item(R.string.map_export_kml, targets.any { it.lat != null }) { share("$name.kml", "application/vnd.google-earth.kml+xml") { MapExport.kml(targets) } }
        if (app == AppId.APRS) item(R.string.map_export_packets, packets.isNotEmpty()) { share("$name-packets.csv", "text/csv") { MapExport.packetsCsv(packets) } }
        if (app == AppId.AIS) item(R.string.map_export_nmea, targets.isNotEmpty()) { share("$name.nmea.txt", "text/plain") { MapExport.nmea() } }
        if (placed) item(R.string.map_forget_position) { Feeds.clearHome() }
    }
}
