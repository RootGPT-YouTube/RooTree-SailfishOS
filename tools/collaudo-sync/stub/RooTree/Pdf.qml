pragma Singleton
import QtQuick
// finto: ogni PDF ha 3 pagine A4 (il vero è C++ con poppler)
QtObject {
    function info(p) { return ({ pages: 3, sizes: [{ w: 595, h: 842 }, { w: 595, h: 842 }, { w: 595, h: 842 }] }) }
}
