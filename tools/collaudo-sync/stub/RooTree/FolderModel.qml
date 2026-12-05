import QtQuick
// finto: ogni cartella contiene «Album», «Vacanze» e un file
ListModel {
    id: m
    property string path
    property bool showHidden: false
    property int sortKey: 2
    property bool descending: false
    property bool dirsFirst: true
    property string error: ""
    property int dirCount: 2
    property int fileCount: 1
    property real filesSize: 4
    property int selectedCount: 0
    // collaudo-tendina: dentro «…/pacco.zip» si è in un archivio
    readonly property string archive: path.indexOf(".zip") > 0 ? path.substring(0, path.indexOf(".zip") + 4) : ""
    readonly property string remote: path.indexOf("/@remote/") === 0 ? path.split("/")[2] : ""
    property bool readOnly: false
    onPathChanged: fill()
    Component.onCompleted: fill()
    function fill() {
        clear()
        append({ name: "Album", path: path + "/Album", isDir: true, isLink: false, linkBroken: false, size: 0, mtime: 0, mode: 0, hidden: false, category: "folder", selected: false })
        append({ name: "Vacanze", path: path + "/Vacanze", isDir: true, isLink: false, linkBroken: false, size: 0, mtime: 0, mode: 0, hidden: false, category: "folder", selected: false })
        append({ name: "a.jpg", path: path + "/a.jpg", isDir: false, isLink: false, linkBroken: false, size: 4, mtime: 0, mode: 0, hidden: false, category: "image", selected: false })
        // collaudo-tendina: nella cartella «Media» anche un'altra foto, un video, un testo e un archivio
        if (path.split("/").pop() === "Media") {
            append({ name: "b.jpg", path: path + "/b.jpg", isDir: false, isLink: false, linkBroken: false, size: 4, mtime: 0, mode: 0, hidden: false, category: "image", selected: false })
            append({ name: "film.mp4", path: path + "/film.mp4", isDir: false, isLink: false, linkBroken: false, size: 9, mtime: 0, mode: 0, hidden: false, category: "video", selected: false })
            append({ name: "nota.txt", path: path + "/nota.txt", isDir: false, isLink: false, linkBroken: false, size: 5, mtime: 0, mode: 0, hidden: false, category: "text", selected: false })
            append({ name: "doc.pdf", path: path + "/doc.pdf", isDir: false, isLink: false, linkBroken: false, size: 6, mtime: 0, mode: 0, hidden: false, category: "pdf", selected: false })
            append({ name: "pacco.zip", path: path + "/pacco.zip", isDir: false, isLink: false, linkBroken: false, size: 7, mtime: 0, mode: 0, hidden: false, category: "archive", selected: false })
            append({ name: "pagina.html", path: path + "/pagina.html", isDir: false, isLink: false, linkBroken: false, size: 8, mtime: 0, mode: 0, hidden: false, category: "code", selected: false })
        }
    }
    function refresh() {}
    function setSorting(k, d, f) { sortKey = k; descending = d; dirsFirst = f }
    function indexOf(n) { return -1 }
    function setSelected(r, s) {}
    function toggleSelected(r) {}
    function selectAll() {}
    function clearSelection() {}
    function selectedPaths() { return [] }
    function coreVersion() { return "banco" }
}
