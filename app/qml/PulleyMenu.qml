import QtQuick
import "."

// Il menù a tendina dall'alto, come il PulleyMenu di Silica (richiesta
// dell'utente del 28/11): si tira giù il contenuto quando è già in cima, le
// voci compaiono dall'alto una dopo l'altra e si accende quella appena
// scoperta; lasciando il dito si esegue la voce accesa. Tirando poco (o
// risalendo) non si accende niente e il menù si richiude da solo.
//
// Contro le scelte involontarie (segnalazione di due utenti del 29/11: una
// passata in su arrivava fino a «Elimina»), dalla 0.9.9-7:
// - il menù si arma solo se il trascinamento COMINCIA col contenuto già in
//   cima: scorrendo verso l'alto dal mezzo e sbattendo contro il bordo non
//   scende niente (bisogna lasciare e tirare di nuovo, come in Silica);
// - una voce vale solo se la si tiene accesa un attimo (holdMs): una passata
//   veloce che la attraversa e lascia non esegue nulla;
// - le voci pericolose vanno tenute di più (dangerHoldMs): la fascia si
//   riempie da sinistra e solo piena la voce è pronta.
//
// Funziona con l'«overshoot» di una Flickable: la Flickable va messa con
// `boundsBehavior: Flickable.DragOverBounds`, `boundsMovement:
// Flickable.StopAtBounds` (il contenuto non si muove da solo oltre il bordo:
// lo sposta questo menù) e `flickableDirection: Flickable.VerticalFlick`
// (sennò un contenuto più corto della vista non si tira). Ciò che deve
// scendere col dito (di solito la Flickable stessa) prende
// `transform: Translate { y: <menù>.pull }`. Il menù va messo sopra quella
// stessa zona (stesse x, y, larghezza): occupa solo l'altezza scoperta.
Item {
    id: pm
    property Flickable flickable
    property bool active: true
    // le voci dall'alto in basso: [{key, text, icon, danger}]. Si accende per
    // prima l'ULTIMA, la più vicina al contenuto (come in Silica): lì va
    // l'azione più comune, in cima quella più pericolosa
    property var model: []
    signal triggered(string key)

    readonly property real rowH: 50 * Style.dp
    readonly property real pad: 10 * Style.dp
    readonly property real menuH: model.length * rowH + 2 * pad
    // quanto è scoperto il menù, in pixel (0 = chiuso). Oltre il bordo Qt
    // sposta il contenuto di metà del dito (visto col banco: 120 px di dito,
    // 48 di overshoot oltre la soglia di trascinamento): ×2 = il menù segue il dito
    readonly property real gain: 2
    readonly property int holdMs: 180
    readonly property int dangerHoldMs: 800
    // il trascinamento è cominciato col contenuto in cima (deciso a ogni nuovo
    // trascinamento; resta vero mentre il menù si richiude, così si chiude piano)
    property bool armed: false
    // quanto la voce accesa è stata tenuta: 0..1 (1 = pronta)
    property real hold: 0
    readonly property bool ready: current >= 0 && hold >= 1
    readonly property real pull: active && armed && flickable ? Math.min(menuH, Math.max(0, -flickable.verticalOvershoot * gain)) : 0
    // la voce accesa, contata dall'alto; -1 = nessuna
    readonly property int current: {
        if (pull <= 0) return -1
        // si accende quando è in vista quasi tutta (85 %): si legge cosa si
        // sceglie (accesa a metà, la voce stava ancora sotto il bordo: banco)
        var fromBottom = Math.floor((pull - pad) / rowH + 0.15) - 1
        if (fromBottom < 0) return -1
        return model.length - 1 - Math.min(fromBottom, model.length - 1)
    }

    height: pull
    clip: true
    visible: pull > 0

    // lasciato il dito con una voce accesa: si esegue (dopo, così la
    // Flickable intanto torna al suo posto e il menù si chiude)
    Connections {
        target: pm.flickable
        function onDraggingVerticallyChanged() {
            var f = pm.flickable
            if (f.draggingVertically) {
                pm.armed = f.contentY <= f.originY + 1
                return
            }
            if (!pm.active) return
            var i = pm.current
            if (pm.ready && i >= 0 && i < pm.model.length) {
                var key = pm.model[i].key
                Qt.callLater(function () { pm.triggered(key) })
            }
        }
    }

    onCurrentChanged: {
        holdAnim.stop()
        hold = 0
        if (current < 0 || current >= model.length) return
        holdAnim.duration = model[current].danger ? dangerHoldMs : holdMs
        holdAnim.start()
    }
    NumberAnimation { id: holdAnim; target: pm; property: "hold"; from: 0; to: 1 }

    // il pannello è alto quanto tutto il menù e scende dall'alto: si vede la
    // parte di sotto, la più vicina al contenuto
    SteelPanel {
        id: panel
        width: parent.width
        height: pm.menuH
        y: pm.pull - pm.menuH
        led: "bottom"
        ledWidth: width * 0.3
        border.width: 0
        // nel tema Sailfish un velo scuro (o chiaro) dell'ambience, come i fogli
        overlay: true
        Column {
            anchors { left: parent.left; right: parent.right; top: parent.top; topMargin: pm.pad }
            Repeater {
                model: pm.model
                delegate: Item {
                    id: row
                    readonly property bool lit: index === pm.current
                    width: parent.width
                    height: pm.rowH
                    // la voce accesa: una fascia di luce col filo LED sui lati
                    Rectangle {
                        id: litBand
                        anchors { fill: parent; leftMargin: Style.margin; rightMargin: Style.margin; topMargin: 3 * Style.dp; bottomMargin: 3 * Style.dp }
                        radius: height / 2
                        visible: row.lit
                        color: modelData.danger ? Style.alpha(Style.danger, 0.10) : Style.accentSoft
                        border.color: modelData.danger ? Style.danger : Style.accent
                        border.width: Style.sailfish ? 0 : Math.max(1, 1.5 * Style.dp)
                        clip: true
                        // pericolosa: si riempie mentre la si tiene, piena = pronta
                        Rectangle {
                            visible: modelData.danger === true
                            anchors { left: parent.left; top: parent.top; bottom: parent.bottom }
                            width: parent.width * pm.hold
                            radius: parent.radius
                            color: Style.alpha(Style.danger, pm.ready ? 0.40 : 0.25)
                        }
                    }
                    Row {
                        anchors.centerIn: parent
                        spacing: 10 * Style.dp
                        Icon {
                            anchors.verticalCenter: parent.verticalCenter
                            visible: name !== ""
                            name: modelData.icon || ""
                            size: 20 * Style.dp
                            tint: Style.sailfish ? (row.lit ? Style.sfHighlight : Style.sfPrimary) : "transparent"
                        }
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            font.family: Style.fontFamily
                            text: modelData.text
                            font.pixelSize: Style.fontL
                            color: modelData.danger && row.lit ? Style.danger
                                 : row.lit ? (Style.sailfish ? Style.sfHighlight : "#ffffff")
                                 : (Style.sailfish ? Style.sfPrimary : Style.text)
                        }
                    }
                }
            }
        }
    }
}
