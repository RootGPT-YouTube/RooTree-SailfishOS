import QtQuick
// finto lettore video per il banco (il vero è C++ con GStreamer)
Rectangle {
    color: "#203040"
    property string source
    property bool playing: false
    property bool ended: false
    property real position: 0
    property real duration: 60000
    readonly property size videoSize: Qt.size(1920, 1080)
    readonly property bool hasVideo: true
    property string error: ""
    readonly property bool ready: source !== ""
    readonly property string decoder: source !== "" ? "hardware" : ""
    function play() { playing = true }
    function pause() { playing = false }
    function seek(ms, accurate) { position = ms }
    function stop() { playing = false; position = 0 }
}
