import QtQuick
import QtQuick.Window
import QtQuick.Controls.Basic
import RooTree
import "."

// Il lettore PDF (0.9.9, richiesta dell'utente del 28/11: i PDF si aprivano in
// un'app esterna). Le pagine una sotto l'altra, su fondo scuro come il visore
// delle immagini; due dita (o un doppio tocco) per ingrandire, e allora si
// scorre anche di lato. Le pagine le disegna poppler (Pdf, image://pdfpage)
// alla larghezza in cui si vedono, ridisegnate più nitide a ingrandimento
// finito. Tirando giù dalla prima pagina scende il menù a tendina.
Popup {
    id: viewer
    property string path
    property var info: ({})
    property real zoom: 1
    // la larghezza a cui sono disegnate le pagine: segue lo zoom solo a gesto
    // finito, sennò ogni passo del pizzico ridisegnerebbe tutto
    property real renderZoom: 1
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
    background: Rectangle { color: Style.sailfish ? Style.bg : "#0d1014" }

    readonly property int pageCount: info.pages || 0
    readonly property real gap: 8 * Style.dp
    readonly property int currentPage: {
        // la pagina che occupa il centro dello schermo
        var c = list.contentY + list.height / 2, y = 0
        for (var i = 0; i < pageCount; ++i) {
            y += pageHeight(i) + gap
            if (y > c) return i
        }
        return Math.max(0, pageCount - 1)
    }

    function openFor(p) {
        path = p
        info = Pdf.info(p)
        zoom = 1
        renderZoom = 1
        open()
        list.contentY = 0
        list.contentX = 0
    }
    function pageHeight(i) {
        var s = info.sizes ? info.sizes[i] : null
        return s ? list.width * zoom * s.h / s.w : list.width * zoom * 1.414
    }
    function zoomAt(z, cx, cy) {
        z = Math.max(1, Math.min(5, z))
        var fx = (list.contentX + cx) / Math.max(1, list.contentWidth)
        var fy = (list.contentY + cy) / Math.max(1, list.contentHeight)
        zoom = z
        list.forceLayout()
        list.contentX = Math.max(0, Math.min(list.contentWidth - list.width, fx * list.contentWidth - cx))
        list.contentY = Math.max(0, fy * list.contentHeight - cy)
    }
    Timer { id: sharpen; interval: 250; onTriggered: viewer.renderZoom = viewer.zoom }

    contentItem: Item {
        ViewerBar {
            id: bar
            anchors { left: parent.left; right: parent.right; top: parent.top }
            z: 2
            title: viewer.path.split("/").pop()
            subtitle: viewer.pageCount > 0
                ? Style.t("Pagina ", "Page ") + (viewer.currentPage + 1) + " / " + viewer.pageCount
                  + (viewer.zoom > 1.01 ? " · " + Math.round(viewer.zoom * 100) + "%" : "")
                : ""
            onCloseClicked: viewer.close()
            IconButton { icon: "share"; onClicked: Opener.share([viewer.path]) }
            IconButton { icon: "openwith"; onClicked: viewer.openWithRequested(viewer.path) }
        }

        ListView {
            id: list
            objectName: "pdfList"
            anchors { left: parent.left; right: parent.right; top: bar.bottom; bottom: parent.bottom }
            clip: true
            visible: viewer.pageCount > 0
            model: viewer.pageCount
            spacing: viewer.gap
            cacheBuffer: height
            // ingrandito si scorre anche di lato
            contentWidth: width * viewer.zoom
            flickableDirection: viewer.zoom > 1.01 ? Flickable.HorizontalAndVerticalFlick : Flickable.VerticalFlick
            // il menù a tendina: tirando giù dalla prima pagina
            boundsBehavior: menu.active ? Flickable.DragOverBounds : Flickable.StopAtBounds
            boundsMovement: Flickable.StopAtBounds
            transform: Translate { y: menu.pull }
            delegate: Rectangle {
                id: page
                width: list.width * viewer.zoom
                height: viewer.pageHeight(index)
                color: "white"
                Image {
                    anchors.fill: parent
                    asynchronous: true
                    cache: false
                    fillMode: Image.Stretch
                    sourceSize.width: Math.round(list.width * viewer.renderZoom * Screen.devicePixelRatio)
                    source: viewer.path ? "image://pdfpage/" + encodeURIComponent(viewer.path) + "#" + index : ""
                }
                BusyIndicator {
                    anchors.centerIn: parent
                    running: parent.children[0].status === Image.Loading
                }
            }
            PinchArea {
                // copre il contenuto intero: segue lo scorrimento
                parent: list.contentItem
                width: Math.max(list.contentWidth, list.width)
                height: Math.max(list.contentHeight, list.height)
                property real startZoom: 1
                onPinchStarted: { startZoom = viewer.zoom; sharpen.stop() }
                onPinchUpdated: function (p) {
                    viewer.zoomAt(startZoom * p.scale, p.center.x - list.contentX, p.center.y - list.contentY)
                }
                onPinchFinished: sharpen.restart()
                MouseArea {
                    anchors.fill: parent
                    onDoubleClicked: function (m) {
                        viewer.zoomAt(viewer.zoom > 1.01 ? 1 : 2.5, m.x - list.contentX, m.y - list.contentY)
                        sharpen.restart()
                    }
                }
            }
        }

        PulleyMenu {
            id: menu
            anchors { left: parent.left; right: parent.right; top: bar.bottom }
            flickable: list
            active: viewer.menuModel.length > 0 && viewer.pageCount > 0
            model: viewer.menuModel
            onTriggered: function (key) { viewer.menuTriggered(key, viewer.path) }
        }

        // protetto da password, o non leggibile: si propone un'altra app
        Column {
            visible: viewer.pageCount === 0
            anchors.centerIn: parent
            width: parent.width * 0.8
            spacing: 12 * Style.dp
            Text {
                font.family: Style.fontFamily
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: viewer.info.locked ? Style.t("Questo PDF è protetto da password.", "This PDF is password protected.")
                                         : (viewer.info.error || Style.t("Il PDF non ha pagine.", "The PDF has no pages."))
                color: Style.text
                font.pixelSize: Style.fontL
            }
            SteelPill {
                anchors.horizontalCenter: parent.horizontalCenter
                text: Style.t("Apri con…", "Open with…")
                onClicked: viewer.openWithRequested(viewer.path)
            }
        }
    }
}
