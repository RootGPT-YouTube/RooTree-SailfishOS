pragma Singleton
import QtQuick
QtObject {
    // collaudo-tendina: le chiamate si registrano qui, il banco le legge
    property var calls: []
    function log(c) { calls = calls.concat([c]) }
    // le pagine web: due browser e Tooter (prende text/html ma non è un browser)
    function actions(p) {
        if (!/\.html?$/.test(p)) return []
        return [{ id: "harbour-rootitanium", name: "RooTitanium", icon: "", isDefault: false, browser: true },
                { id: "harbour-tooterb", name: "Tooter", icon: "", isDefault: false, browser: false },
                { id: "sailfish-browser", name: "Browser", icon: "", isDefault: true, browser: true }]
    }
    function mimeType(p) { return /\.txt$/.test(p) ? "text/plain" : /\.jpg$/.test(p) ? "image/jpeg" : /\.mp4$/.test(p) ? "video/mp4" : /\.pdf$/.test(p) ? "application/pdf" : /\.html?$/.test(p) ? "text/html" : "" }
    function lastError() { return "" }
    function openDefault(p) { log("open:" + p); return true }
    function share(l) { log("share:" + l.join(",")); return true }
    function openWith(p, id) { log("openwith:" + p + ":" + id) }
    function readText(p) { return ({ text: "prima riga\nseconda riga\nterza riga" }) }
}
