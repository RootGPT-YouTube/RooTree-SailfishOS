import QtQuick
import QtQuick.Controls.Basic
import RooTree
import "."

// Il lettore video (0.9.9, richiesta dell'utente del 28/11): a tutto schermo
// come il visore delle immagini; un tocco mostra e nasconde le barre, il disco
// al centro avvia e ferma, la barra in basso dice dove si è e ci si sposta
// trascinando. Tirando giù il video scende il menù a tendina. Tornando a
// un'altra app il video si ferma.
Popup {
    id: viewer
    property string path
    property var entry: ({})       // {name, size, mtime}
    property bool chrome: true
    property var menuModel: []
    signal openWithRequested(string path)
    signal menuTriggered(string key, string path)

    parent: Overlay.overlay
    x: 0; y: 0
    width: parent ? parent.width : 0
    height: parent ? parent.height : 0
    padding: 0
    modal: true
    closePolicy: Popup.NoAutoClose
    background: Rectangle { color: "#000000" }

    function openFor(p, e) {
        path = p
        entry = e || ({ name: p.split("/").pop() })
        chrome = true
        player.source = p
        open()
        player.play()
    }
    function pausePlayback() { player.pause() }
    function stop() {
        player.stop()
        player.source = ""
    }
    onClosed: stop()

    // un'altra app davanti (o lo schermo spento): il video si ferma
    Connections {
        target: Qt.application
        function onStateChanged() { if (Qt.application.state !== Qt.ApplicationActive && player.playing) player.pause() }
    }
    // mentre suona le barre spariscono da sole dopo un po'
    Timer {
        id: hideChrome
        interval: 3500
        running: viewer.opened && viewer.chrome && player.playing && !seekArea.pressed && menu.pull === 0
        onTriggered: viewer.chrome = false
    }

    function clock(ms) {
        var s = Math.floor(Math.max(0, ms) / 1000)
        var h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60
        s = s % 60
        return (h > 0 ? h + ":" + (m < 10 ? "0" : "") : "") + m + ":" + (s < 10 ? "0" : "") + s
    }

    contentItem: Item {
        // come nel visore delle immagini: una Flickable che non scorre, misura
        // solo il tiro verso il basso per il menù a tendina
        Flickable {
            id: pull
            objectName: "pull"
            anchors.fill: parent
            contentWidth: width
            contentHeight: height
            flickableDirection: Flickable.VerticalFlick
            boundsBehavior: Flickable.DragOverBounds
            boundsMovement: Flickable.StopAtBounds
            interactive: viewer.menuModel.length > 0
            transform: Translate { y: menu.pull }
            VideoPlayer {
                id: player
                objectName: "player"
                width: pull.width
                height: pull.height
            }
            MouseArea {
                width: pull.width
                height: pull.height
                onClicked: viewer.chrome = !viewer.chrome
                onDoubleClicked: player.playing ? player.pause() : player.play()
            }
            BusyIndicator {
                x: (pull.width - width) / 2
                y: (pull.height - height) / 2
                running: viewer.opened && !player.ready && player.error === ""
            }
            // il disco grande al centro: avvia / ferma. Dentro la Flickable:
            // un tiro che parte da qui apre lo stesso il menù (fuori, il disco
            // si prendeva il dito, visto col banco)
            IconButton {
                id: bigPlay
                objectName: "bigPlay"
                width: 96 * Style.dp
                height: width
                x: (pull.width - width) / 2
                y: (pull.height - height) / 2
                discScale: 1
                visible: viewer.chrome && player.error === ""
                icon: player.playing ? "pause" : "play"
                onClicked: player.playing ? player.pause() : player.play()
            }
            Text {
                font.family: Style.fontFamily
                x: pull.width * 0.1
                width: pull.width * 0.8
                y: pull.height / 2 + 50 * Style.dp
                visible: player.error !== ""
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: Style.t("Il video non si riesce a riprodurre: ", "The video cannot be played: ") + player.error
                color: Style.dim
                font.pixelSize: Style.fontM
            }
        }


        PulleyMenu {
            id: menu
            anchors { left: parent.left; right: parent.right }
            y: viewer.chrome ? bar.height : 0
            flickable: pull
            model: viewer.menuModel
            onTriggered: function (key) { viewer.menuTriggered(key, viewer.path) }
        }

        ViewerBar {
            id: bar
            anchors { left: parent.left; right: parent.right; top: parent.top }
            visible: viewer.chrome
            title: viewer.entry.name || ""
            subtitle: [player.duration > 0 ? viewer.clock(player.duration) : "",
                       player.hasVideo ? player.videoSize.width + "×" + player.videoSize.height : "",
                       viewer.entry.size ? Style.size(viewer.entry.size) : "",
                       // il motore: decoder del telefono o GStreamer di ripiego
                       player.decoder === "hardware" ? "HW" : player.decoder === "software" ? "SW" : "",
                       Style.date(viewer.entry.mtime)].filter(function (x) { return x !== "" }).join(" · ")
            onCloseClicked: viewer.close()
            IconButton { icon: "share"; onClicked: Opener.share([viewer.path]) }
            IconButton { icon: "openwith"; onClicked: { player.pause(); viewer.openWithRequested(viewer.path) } }
        }

        // in basso: tempo, barra di avanzamento d'acciaio col filo LED, durata
        SteelPanel {
            id: controls
            anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
            height: Style.bar + 8 * Style.dp
            visible: viewer.chrome && player.error === ""
            led: "top"
            ledWidth: width * 0.3
            Text {
                id: now
                font.family: Style.fontFamily
                anchors { left: parent.left; leftMargin: Style.margin; verticalCenter: parent.verticalCenter }
                width: 52 * Style.dp
                text: viewer.clock(seekArea.pressed ? seekArea.target : player.position)
                color: Style.text
                font.pixelSize: Style.fontS
            }
            Text {
                id: total
                font.family: Style.fontFamily
                anchors { right: parent.right; rightMargin: Style.margin; verticalCenter: parent.verticalCenter }
                width: 52 * Style.dp
                horizontalAlignment: Text.AlignRight
                text: viewer.clock(player.duration)
                color: Style.dim
                font.pixelSize: Style.fontS
            }
            Item {
                id: track
                anchors { left: now.right; right: total.left; leftMargin: 6 * Style.dp; rightMargin: 6 * Style.dp; verticalCenter: parent.verticalCenter }
                height: parent.height
                readonly property real frac: player.duration > 0
                    ? Math.max(0, Math.min(1, (seekArea.pressed ? seekArea.target : player.position) / player.duration)) : 0
                // la scanalatura incisa nell'acciaio
                Rectangle {
                    id: groove
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    height: 6 * Style.dp
                    radius: height / 2
                    color: Style.sailfish ? Style.alpha(Style.sfPrimary, 0.2) : "#0d1014"
                    border.color: Style.sailfish ? "transparent" : "#3c4651"
                    border.width: 1
                }
                // la parte già vista: il filo LED
                Rectangle {
                    anchors { left: groove.left; verticalCenter: groove.verticalCenter }
                    width: Math.max(height, groove.width * track.frac)
                    height: 4 * Style.dp
                    radius: height / 2
                    color: Style.accent
                }
                // la manopola: un piccolo disco d'acciaio
                Rectangle {
                    x: groove.width * track.frac - width / 2
                    anchors.verticalCenter: groove.verticalCenter
                    width: (seekArea.pressed ? 22 : 16) * Style.dp
                    height: width
                    radius: width / 2
                    gradient: Style.sailfish ? null : knobSteel
                    color: Style.sfHighlight
                    border.color: Style.accent
                    border.width: Style.sailfish ? 0 : 1.5 * Style.dp
                    Behavior on width { NumberAnimation { duration: 80 } }
                    readonly property Gradient knobSteel: Gradient {
                        GradientStop { position: 0; color: "#c9d3dd" }
                        GradientStop { position: 1; color: "#5d6a77" }
                    }
                }
                MouseArea {
                    id: seekArea
                    objectName: "seek"
                    anchors.fill: parent
                    preventStealing: true
                    property real target: 0
                    property bool wasPlaying: false
                    function at(x) { return Math.max(0, Math.min(1, x / width)) * player.duration }
                    onPressed: function (m) {
                        wasPlaying = player.playing
                        target = at(m.x)
                    }
                    onPositionChanged: function (m) {
                        target = at(m.x)
                        player.seek(target, false)
                    }
                    onReleased: function (m) {
                        target = at(m.x)
                        player.seek(target, true)
                    }
                }
            }
        }
    }
}
