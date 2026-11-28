pragma Singleton
import QtQuick
QtObject {
    // collaudo-tendina: le chiamate si registrano qui, il banco le legge
    property var calls: []
    function log(c) { calls = calls.concat([c]) }
    function actions(p) { return [] }
    function mimeType(p) { return /\.txt$/.test(p) ? "text/plain" : /\.jpg$/.test(p) ? "image/jpeg" : /\.mp4$/.test(p) ? "video/mp4" : /\.pdf$/.test(p) ? "application/pdf" : "" }
    function lastError() { return "" }
    function openDefault(p) { log("open:" + p); return true }
    function share(l) { log("share:" + l.join(",")); return true }
    function openWith(p, id) { log("openwith:" + p + ":" + id) }
    function readText(p) { return ({ text: "prima riga\nseconda riga\nterza riga" }) }
}
