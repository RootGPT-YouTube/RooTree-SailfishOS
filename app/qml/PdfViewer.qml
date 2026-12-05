import QtQuick
import QtQuick.Window
import QtQuick.Controls.Basic
import RooTree
import "."

// Il lettore PDF (0.9.9, richiesta dell'utente del 28/11: i PDF si aprivano in
// un'app esterna). Le pagine una sotto l'altra, su fondo scuro come il visore
// delle immagini; due dita (o un doppio tocco) per ingrandire, e allora si
// scorre anche di lato (il punto fra le dita resta fermo). Le pagine le disegna poppler (Pdf, image://pdfpage)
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
    // 0.9.9-7 (segnalazione del 29/11: lo zoom non finiva dove si pizzicava):
    // la geometria è esatta e tutta proporzionale allo zoom, spazi compresi.
    // `tops[i]` = dove comincia la pagina i a zoom 1, `tops[pageCount]` = il
    // fondo; a zoom z tutto è moltiplicato per z, così un punto del documento
    // ha coordinate (x, y) * z e lo si può tenere fermo sotto le dita.
    // (Prima era una ListView, che l'altezza totale la stima: l'ancora del
    // pizzico scivolava, e ricalcolata a ogni passo accumulava lo scarto.)
    readonly property var tops: {
        var t = [0], w = flick.width, y = 0
        for (var i = 0; i < pageCount; ++i) {
            var s = info.sizes ? info.sizes[i] : null
            y += (s && s.w > 0 ? w * s.h / s.w : w * 1.414) + gap
            t.push(y)
        }
        return t
    }
    readonly property int currentPage: {
        // la pagina che occupa il centro dello schermo (ricerca binaria)
        var c = (flick.contentY + flick.height / 2) / zoom, lo = 0, hi = pageCount - 1
        while (lo < hi) {
            var mid = (lo + hi + 1) >> 1
            if (tops[mid] <= c) lo = mid
            else hi = mid - 1
        }
        return Math.max(0, lo)
    }

    function openFor(p) {
        path = p
        info = Pdf.info(p)
        zoom = 1
        renderZoom = 1
        open()
        flick.contentY = 0
        flick.contentX = 0
    }
    function clampView() {
        flick.contentX = Math.max(0, Math.min(flick.contentWidth - flick.width, flick.contentX))
        flick.contentY = Math.max(0, Math.min(flick.contentHeight - flick.height, flick.contentY))
    }
    // il punto del documento (dx, dy, a zoom 1) va sotto (cx, cy) della vista
    function placeAt(z, dx, dy, cx, cy) {
        zoom = Math.max(1, Math.min(5, z))
        flick.contentX = dx * zoom - cx
        flick.contentY = dy * zoom - cy
        clampView()
    }
    // ingrandisce tenendo fermo il punto (cx, cy) della vista
    function zoomAt(z, cx, cy) {
        placeAt(z, (flick.contentX + cx) / zoom, (flick.contentY + cy) / zoom, cx, cy)
    }
    Timer { id: sharpen; interval: 250; onTriggered: viewer.renderZoom = viewer.zoom }

    contentItem: Item {
        objectName: "pdfViewerRoot"
        property alias zoom: viewer.zoom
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

        Flickable {
            id: flick
            objectName: "pdfList"
            anchors { left: parent.left; right: parent.right; top: bar.bottom; bottom: parent.bottom }
            clip: true
            visible: viewer.pageCount > 0
            contentWidth: width * viewer.zoom
            contentHeight: Math.max(0, viewer.tops[viewer.pageCount] - viewer.gap) * viewer.zoom
            // ingrandito si scorre anche di lato
            flickableDirection: viewer.zoom > 1.01 ? Flickable.HorizontalAndVerticalFlick : Flickable.VerticalFlick
            // durante il pizzico la vista la muove solo il pizzico
            interactive: !pinch.pinching
            // il menù a tendina: tirando giù dalla prima pagina
            boundsBehavior: menu.active ? Flickable.DragOverBounds : Flickable.StopAtBounds
            boundsMovement: Flickable.StopAtBounds
            transform: Translate { y: menu.pull }

            Repeater {
                model: viewer.pageCount
                delegate: Rectangle {
                    id: page
                    readonly property real pageTop: viewer.tops[index] * viewer.zoom
                    // disegnata solo se è vicina alla vista (uno schermo sopra e
                    // uno sotto): con mille pagine non si caricano mille immagini
                    readonly property bool near: pageTop + height > flick.contentY - flick.height
                                                 && pageTop < flick.contentY + 2 * flick.height
                    x: 0
                    y: pageTop
                    width: flick.width * viewer.zoom
                    height: (viewer.tops[index + 1] - viewer.tops[index] - viewer.gap) * viewer.zoom
                    color: "white"
                    Loader {
                        anchors.fill: parent
                        active: page.near
                        sourceComponent: Item {
                            Image {
                                id: img
                                anchors.fill: parent
                                asynchronous: true
                                cache: false
                                fillMode: Image.Stretch
                                // oltre 4096 px la GPU del telefono non tiene la
                                // texture: si allarga quella (un po' meno nitida)
                                sourceSize.width: Math.min(4096, Math.round(flick.width * viewer.renderZoom * Screen.devicePixelRatio))
                                source: viewer.path ? "image://pdfpage/" + encodeURIComponent(viewer.path) + "#" + index : ""
                            }
                            BusyIndicator {
                                anchors.centerIn: parent
                                running: img.status === Image.Loading
                            }
                        }
                    }
                }
            }
            PinchArea {
                id: pinch
                // copre il contenuto intero: segue lo scorrimento
                width: Math.max(flick.contentWidth, flick.width)
                height: Math.max(flick.contentHeight, flick.height)
                property real startZoom: 1
                property real docX: 0
                property real docY: 0
                // le coordinate del pizzico, nella vista (non nel contenuto, che si muove)
                function inView(pt) { return pinch.mapToItem(flick, pt.x, pt.y) }
                onPinchStarted: function (p) {
                    sharpen.stop()
                    flick.cancelFlick()
                    startZoom = viewer.zoom
                    // il punto del documento fra le dita, fissato all'inizio
                    var c = inView(p.startCenter)
                    docX = (flick.contentX + c.x) / viewer.zoom
                    docY = (flick.contentY + c.y) / viewer.zoom
                }
                onPinchUpdated: function (p) {
                    // resta sotto le dita anche se le dita si spostano insieme
                    var c = inView(p.center)
                    viewer.placeAt(startZoom * p.scale, docX, docY, c.x, c.y)
                }
                onPinchFinished: sharpen.restart()
                MouseArea {
                    anchors.fill: parent
                    onDoubleClicked: function (m) {
                        var c = pinch.inView(Qt.point(m.x, m.y))
                        viewer.zoomAt(viewer.zoom > 1.01 ? 1 : 2.5, c.x, c.y)
                        sharpen.restart()
                    }
                }
            }
        }

        PulleyMenu {
            id: menu
            anchors { left: parent.left; right: parent.right; top: bar.bottom }
            flickable: flick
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
