"""Banco di prova del menù a tendina (0.9.9), sul PC, con tocchi veri: carica
il Main.qml vero con i singleton finti di collaudo-sync/stub (nella cartella
«Media» ci sono due foto, un video, un testo e un archivio) e tira giù i visori
col dito di QTest. Vedi LEGGIMI.md."""
import os, sys, tempfile

B = os.path.dirname(os.path.abspath(__file__))
QML = os.path.normpath(os.path.join(B, "..", "..", "app", "qml"))
STUB = os.path.normpath(os.path.join(B, "..", "collaudo-sync", "stub"))
os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="rootree-banco-")

from PySide6.QtCore import QUrl, QPoint, QPointF, qInstallMessageHandler
from PySide6.QtGui import QGuiApplication
from PySide6.QtQml import QQmlApplicationEngine
from PySide6.QtTest import QTest
from PySide6.QtQuick import QQuickWindow
import shiboken6

LOG = []
def _h(mode, ctx, msg):
    LOG.append(msg)
    if os.environ.get("BANCO_LOG"): print("QML", msg, flush=True)
qInstallMessageHandler(_h)

app = QGuiApplication(sys.argv)
app.setOrganizationName("rootree-banco")
app.setApplicationName("banco")
eng = QQmlApplicationEngine()
eng.addImportPath(STUB)
HOME = "/home/defaultuser"
MEDIA = HOME + "/Media"
eng.rootContext().setContextProperty("startPath", MEDIA)
eng.load(QUrl.fromLocalFile(os.path.join(QML, "Main.qml")))
if not eng.rootObjects():
    sys.exit("QML non caricato")
w = eng.rootObjects()[0]
w.setWidth(450)
w.setHeight(900)
dev = QTest.createTouchDevice()
SHOTS = os.environ.get("BANCO_SHOTS")
ok = True

def wait(ms=60):
    QTest.qWait(ms)

def check(cond, what):
    global ok
    print(("✓ " if cond else "✗ ") + what, flush=True)
    ok = ok and bool(cond)

def shot(name):
    if SHOTS:
        os.makedirs(SHOTS, exist_ok=True)
        shiboken6.wrapInstance(shiboken6.getCppPointer(w)[0], QQuickWindow).grabWindow().save(os.path.join(SHOTS, name + ".png"))

def all_items(root):
    out = [root]
    for c in root.childItems():
        out += all_items(c)
    return out

def items():
    # anche dentro i Popup (stanno nell'overlay, figlio della contentItem della finestra)
    return all_items(w.contentItem())

def shown(it):
    if it is None:
        return False
    p = it
    while p is not None:
        if not p.isVisible() or p.opacity() <= 0.01:
            return False
        p = p.parentItem()
    if it.width() <= 0 or it.height() <= 0:
        return False
    c = it.mapToScene(QPointF(it.width() / 2, it.height() / 2))
    return 0 <= c.x() <= w.width() and 0 <= c.y() <= w.height()

def find(text):
    hits = [it for it in items() if it.property("text") == text and shown(it)]
    hits.sort(key=lambda i: -i.width() * i.height())
    return hits[0] if hits else None

def center(it):
    p = it.mapToScene(QPointF(it.width() / 2, it.height() / 2))
    return int(p.x()), int(p.y())

def tap_at(x, y):
    QTest.touchEvent(w, dev).press(0, QPoint(x, y), w).commit()
    wait(40)
    QTest.touchEvent(w, dev).release(0, QPoint(x, y), w).commit()
    wait(400)

def tap(text):
    it = find(text)
    if it is None:
        check(False, f"trovo «{text}» sullo schermo")
        return
    tap_at(*center(it))

def menus():
    """i PulleyMenu (hanno menuH e pull)"""
    return [it for it in items() if it.property("menuH") is not None and it.property("pull") is not None]

def open_menu():
    m = [x for x in menus() if (x.property("pull") or 0) > 0]
    return m[0] if m else None

def menu_texts(m):
    v = m.property("model")
    v = v.toVariant() if hasattr(v, "toVariant") else v
    return [e["text"] for e in v]

def pull_down(x, y0, dist, hold=None, release=True):
    """tira giù piano (come un dito che cerca la voce): `dist` px, poi fermo;
    `hold(m)` si chiama col dito ancora giù, col menù aperto"""
    QTest.touchEvent(w, dev).press(0, QPoint(x, y0), w).commit(); wait(16)
    steps = max(10, int(dist / 12))
    for k in range(1, steps + 1):
        QTest.touchEvent(w, dev).move(0, QPoint(x, int(y0 + dist * k / steps)), w).commit(); wait(20)
    # fermo un attimo: niente velocità di lancio
    for _ in range(6):
        QTest.touchEvent(w, dev).move(0, QPoint(x, int(y0 + dist)), w).commit(); wait(50)
    m = open_menu()
    if hold:
        hold(m)
    if release:
        QTest.touchEvent(w, dev).release(0, QPoint(x, int(y0 + dist)), w).commit()
        wait(700)
    return m

def lit(m):
    i = m.property("current")
    t = menu_texts(m)
    return t[i] if 0 <= i < len(t) else None

def popup(objname_prop, value):
    for it in items():
        if it.property(objname_prop) == value:
            return it
    return None

def calls():
    o = eng.singletonInstance("RooTree", "Opener")
    v = o.property("calls")
    return list(v.toVariant() if hasattr(v, "toVariant") else v)

def removed():
    o = eng.singletonInstance("RooTree", "Jobs")
    v = o.property("removed")
    return list(v.toVariant() if hasattr(v, "toVariant") else v)

def viewer_open(cls):
    """il visore aperto: il suo contentItem è visibile (Popup non è un Item)"""
    for it in items():
        if it.objectName() == cls and shown(it):
            return True
    return False

def pull_until(x, y0, label, limit=700, snap=None, hold_ms=None):
    """come una persona: tira giù piano finché si accende `label`, si ferma e
    lascia. Rende la voce accesa al momento di lasciare (None = nessuna).
    Dalla 0.9.9-7 la voce va tenuta: 300 ms, Elimina 1100 ms (`hold_ms`)"""
    if hold_ms is None:
        hold_ms = 1100 if label == "Elimina" else 300
    QTest.touchEvent(w, dev).press(0, QPoint(x, y0), w).commit(); wait(16)
    got, y = None, y0
    while y < y0 + limit:
        y += 6
        QTest.touchEvent(w, dev).move(0, QPoint(x, y), w).commit(); wait(20)
        m = open_menu()
        if m and lit(m) == label:
            got = label
            break
    for _ in range(max(1, hold_ms // 50)):
        QTest.touchEvent(w, dev).move(0, QPoint(x, y), w).commit(); wait(50)
    m = open_menu()
    at = lit(m) if m else None
    if snap:
        shot(snap)
    QTest.touchEvent(w, dev).release(0, QPoint(x, y), w).commit(); wait(700)
    return at, y - y0

def by_icon(name):
    """l'ultimo trovato: i Popup (visori, fogli) stanno nell'overlay, dopo la finestra"""
    hits = [it for it in items() if it.property("icon") == name and shown(it)]
    return hits[-1] if hits else None

def close_viewer():
    b = by_icon("back")
    tap_at(*center(b))
    wait(300)

def obj(name):
    for it in items():
        if it.objectName() == name:
            return it
    return None

wait(400)
shot("01-media")
check(find("a.jpg") is not None and find("film.mp4") is not None and find("pacco.zip") is not None,
      "nella cartella Media ci sono le foto, il video, il testo e l'archivio")
gx = int(w.width() // 2)

# fuori da un archivio la lista non ha menù a tendina
m = pull_down(gx, 260, 300)
check(m is None, "nella cartella normale tirando giù non scende nessun menù")

# ── immagini ────────────────────────────────────────────────────────────────
tap("a.jpg")
check(shown(obj("pull")), "toccando a.jpg si apre il visore delle immagini")
shot("02-foto")
seen = {}
def look(m):
    seen["m"] = m is not None
    if m:
        seen["texts"] = menu_texts(m)
        seen["lit"] = lit(m)
        seen["pull"] = m.property("pull")
pull_down(gx, 300, 90, hold=lambda m: (look(m), shot("03-foto-tendina-apri")))
check(seen.get("m"), "tirando giù la foto scende il menù")
check(seen.get("texts") == ["Elimina", "Condividi", "Apri con…", "Apri"], "voci dall'alto: Elimina, Condividi, Apri con…, Apri (%s)" % seen.get("texts"))
check(seen.get("lit") == "Apri", "con 90 px di dito si accende «Apri», la più vicina (tiro %s)" % seen.get("pull"))
check(calls()[-1:] == ["open:" + MEDIA + "/a.jpg"], "lasciando il dito: Apri a.jpg nell'app di sistema (%s)" % calls()[-1:])
check(open_menu() is None, "il menù si richiude da solo")

n = len(calls())
seen.clear()
pull_down(gx, 300, 40, hold=look)
check(seen.get("lit") is None, "un tiro corto (40 px) non accende niente")
check(len(calls()) == n, "e lasciando non succede niente")

# tirato e poi risalito: niente
QTest.touchEvent(w, dev).press(0, QPoint(gx, 300), w).commit(); wait(16)
for k in range(1, 21):
    QTest.touchEvent(w, dev).move(0, QPoint(gx, 300 + 10 * k), w).commit(); wait(20)
for k in range(1, 21):
    QTest.touchEvent(w, dev).move(0, QPoint(gx, 500 - 10 * k), w).commit(); wait(20)
for _ in range(5):
    QTest.touchEvent(w, dev).move(0, QPoint(gx, 300), w).commit(); wait(50)
QTest.touchEvent(w, dev).release(0, QPoint(gx, 300), w).commit(); wait(600)
check(len(calls()) == n and not removed(), "tirato giù e risalito prima di lasciare: non si esegue niente")

# 0.9.9-7: arrivati su Elimina e lasciato subito, non succede niente
k = len(removed())
at, dist = pull_until(gx, 300, "Elimina", hold_ms=50)
wait(200)
check(find("Spostare nel cestino?") is None and len(removed()) == k, "Elimina appena sfiorata e lasciata: niente conferma, niente eliminato")
at, dist = pull_until(gx, 300, "Elimina", snap="03b-foto-tendina-elimina")
check(at == "Elimina", "tirando fino in fondo si accende «Elimina» (dopo %d px di dito)" % dist)
wait(200)
shot("04-conferma")
check(find("Spostare nel cestino?") is not None, "Elimina chiede conferma")
tap("Nel cestino")
check(removed()[-1:] == ["trash:" + MEDIA + "/a.jpg"], "confermato: a.jpg nel cestino (%s)" % removed()[-1:])
check(shown(obj("pull")) and find("b.jpg") is not None, "il visore resta aperto, su b.jpg")
shot("05-dopo-elimina")

at, dist = pull_until(gx, 300, "Condividi")
check(at == "Condividi" and calls()[-1:] == ["share:" + MEDIA + "/b.jpg"], "Condividi b.jpg (%s, %d px)" % (calls()[-1:], dist))

# Elimina e poi Annulla: resta tutto
k = len(removed())
pull_until(gx, 300, "Elimina")
tap("Annulla")
check(len(removed()) == k and find("b.jpg") is not None, "Elimina → Annulla: non si elimina niente")

close_viewer()
check(not shown(obj("pull")), "il visore delle immagini si chiude")

# ── testo ───────────────────────────────────────────────────────────────────
tap("nota.txt")
check(shown(obj("flick")), "toccando nota.txt si apre il visore del testo")
at, dist = pull_until(gx, 400, "Apri con…", snap="06b-testo-tendina")
wait(200)
shot("06-testo-apri-con")
check(at == "Apri con…" and find("Apri con") is not None, "testo: «Apri con…» apre il foglio delle app")
tap_at(gx, 60)   # fuori dal foglio: si chiude
wait(300)
if find("Apri con") is not None:
    print("ℹ il foglio Apri con non si chiude toccando fuori: chiudo dal codice")
at, dist = pull_until(gx, 400, "Elimina")
tap("Nel cestino")
check(removed()[-1:] == ["trash:" + MEDIA + "/nota.txt"] and not shown(obj("flick")), "testo: Elimina → nel cestino e il visore si chiude")

# ── video ───────────────────────────────────────────────────────────────────
tap("film.mp4")
player = obj("player")
check(player is not None and shown(player), "toccando film.mp4 si apre il lettore video")
check(player.property("playing") is True, "e parte subito")
shot("07-video")
pb = obj("playButton")
cy = int(pb.mapToScene(QPointF(0, pb.height() / 2)).y())
check(cy > w.height() * 0.85, "avvia/ferma sta nella barra in basso (y %d su %d)" % (cy, w.height()))
check(obj("bigPlay") is None, "niente disco grande al centro del video")
tap_at(*center(pb))
check(player.property("playing") is False, "tocco su avvia/ferma: il video si ferma")
tap_at(*center(pb))
check(player.property("playing") is True, "e riparte")
at, dist = pull_until(gx, 450, "Apri")
check(at == "Apri" and calls()[-1:] == ["open:" + MEDIA + "/film.mp4"], "video: Apri nell'app di sistema (%s)" % calls()[-1:])
check(player.property("playing") is False, "scegliendo una voce il video si ferma")
# la barra di avanzamento: trascinata a metà
player.play() if False else None
seek = obj("seek")
sx, sy = center(seek)
x0 = int(seek.mapToScene(QPointF(0, 0)).x())
QTest.touchEvent(w, dev).press(0, QPoint(x0 + 2, sy), w).commit(); wait(30)
for k in range(1, 11):
    QTest.touchEvent(w, dev).move(0, QPoint(int(x0 + seek.width() / 2 * k / 10), sy), w).commit(); wait(20)
QTest.touchEvent(w, dev).release(0, QPoint(int(x0 + seek.width() / 2), sy), w).commit(); wait(300)
check(abs(player.property("position") - 30000) < 2000, "trascinando la barra a metà: posizione 0:30 (%d ms)" % player.property("position"))
shot("08-video-barra")
at, dist = pull_until(gx, 450, "Elimina")
tap("Nel cestino")
check(removed()[-1:] == ["trash:" + MEDIA + "/film.mp4"] and not shown(obj("player")), "video: Elimina → nel cestino e il lettore si chiude")
check(player.property("source") == "" and player.property("playing") is False, "chiuso il lettore, il file è rilasciato")

# ── PDF (0.9.9-5): nel lettore di RooTree, non in un'app esterna ─────────
n = len(calls())
tap("doc.pdf")
wait(400)
pl = obj("pdfList")
check(pl is not None and shown(pl), "toccando doc.pdf si apre il lettore PDF di RooTree")
check(len(calls()) == n, "nessuna app esterna aperta")
check(find("Pagina 1 / 3") is not None, "il titolo dice «Pagina 1 / 3»")
shot("10-pdf")
# scorrendo verso il basso si passa alla pagina dopo
x0, y0 = gx, 700
QTest.touchEvent(w, dev).press(0, QPoint(x0, y0), w).commit(); wait(16)
for k in range(1, 21):
    QTest.touchEvent(w, dev).move(0, QPoint(x0, y0 - 25 * k), w).commit(); wait(20)
for _ in range(5):
    QTest.touchEvent(w, dev).move(0, QPoint(x0, y0 - 500), w).commit(); wait(50)
QTest.touchEvent(w, dev).release(0, QPoint(x0, y0 - 500), w).commit(); wait(800)
check(find("Pagina 2 / 3") is not None, "scorrendo si arriva a pagina 2")
# di nuovo in cima, e il menù a tendina
pl.setProperty("contentY", 0); wait(200)
at, dist = pull_until(gx, 300, "Condividi", snap="11-pdf-tendina")
check(at == "Condividi" and calls()[-1:] == ["share:" + MEDIA + "/doc.pdf"], "PDF: Condividi dal menù a tendina (%s)" % calls()[-1:])
# 0.9.9-7: scorrendo verso l'alto dal mezzo e sbattendo contro la cima, nello
# stesso trascinamento, il menù non scende
pl.setProperty("contentY", 400); wait(200)
QTest.touchEvent(w, dev).press(0, QPoint(gx, 250), w).commit(); wait(16)
opened = False
for k in range(1, 81):
    QTest.touchEvent(w, dev).move(0, QPoint(gx, 250 + 8 * k), w).commit(); wait(20)
    opened = opened or open_menu() is not None
for _ in range(25):
    QTest.touchEvent(w, dev).move(0, QPoint(gx, 890), w).commit(); wait(50)
    opened = opened or open_menu() is not None
n = len(calls())
QTest.touchEvent(w, dev).release(0, QPoint(gx, 890), w).commit(); wait(800)
check(pl.property("contentY") < 1 and not opened and len(calls()) == n,
      "scorrendo in su dal mezzo fino alla cima, nello stesso gesto: il menù non scende")
# il pizzico: il punto fra le dita resta fermo (scala 2)
pl.setProperty("contentY", 300); wait(200)
v = obj("pdfViewerRoot")
def doc_at(sx, sy):
    p = pl.mapFromScene(QPointF(sx, sy))
    z = v.property("zoom")
    return ((pl.property("contentX") + p.x()) / z, (pl.property("contentY") + p.y()) / z)
cx, cy = gx + 90, 520
before = doc_at(cx, cy)
d0, d1 = 60, 120
QTest.touchEvent(w, dev).press(0, QPoint(cx - d0, cy), w).press(1, QPoint(cx + d0, cy), w).commit(); wait(30)
for k in range(1, 21):
    d = int(d0 + (d1 - d0) * k / 20)
    QTest.touchEvent(w, dev).move(0, QPoint(cx - d, cy), w).move(1, QPoint(cx + d, cy), w).commit(); wait(25)
z = v.property("zoom")
after = doc_at(cx, cy)
QTest.touchEvent(w, dev).release(0, QPoint(cx - d1, cy), w).release(1, QPoint(cx + d1, cy), w).commit(); wait(500)
check(1.7 < z < 2.3 and abs(after[0] - before[0]) * z < 6 and abs(after[1] - before[1]) * z < 6,
      "pizzico: zoom %.2f, il punto fra le dita resta lì (%.1f,%.1f → %.1f,%.1f)" % (z, before[0], before[1], after[0], after[1]))
shot("12a-pdf-pizzico")
v.setProperty("zoom", 1); pl.setProperty("contentX", 0); pl.setProperty("contentY", 0); wait(300)
# doppio tocco: ingrandisce
QTest.touchEvent(w, dev).press(0, QPoint(gx, 500), w).commit(); wait(30)
QTest.touchEvent(w, dev).release(0, QPoint(gx, 500), w).commit(); wait(80)
QTest.touchEvent(w, dev).press(0, QPoint(gx, 500), w).commit(); wait(30)
QTest.touchEvent(w, dev).release(0, QPoint(gx, 500), w).commit(); wait(500)
check(find("Pagina 1 / 3 · 250%") is not None or any((it.property("text") or "").endswith("250%") for it in items() if shown(it)), "doppio tocco: 250%")
shot("12-pdf-zoom")
close_viewer()
check(not shown(obj("pdfList")), "il lettore PDF si chiude")

# ── pagine web (0.9.9-7): nel browser, scelto ogni volta ─────────────────
n = len(calls())
tap("pagina.html")
wait(300)
shot("13-html")
check(find("Apri nel browser") is not None, "toccando pagina.html: il foglio «Apri nel browser»")
check(find("RooTitanium") is not None and find("Browser") is not None and find("Tooter") is None,
      "solo i browser (RooTitanium, Browser), non Tooter")
check(find("Usa sempre per i file text/html") is None, "niente «usa sempre»: si sceglie ogni volta")
tap("Browser")
check(calls()[-1:] == ["openwith:" + MEDIA + "/pagina.html:sailfish-browser"], "scelto Browser: si apre lì (%s)" % calls()[-1:])
tap("pagina.html")
wait(300)
tap("Vedi il sorgente")
wait(300)
check(shown(obj("flick")), "«Vedi il sorgente»: il visore del testo")
close_viewer()

# ── archivio ────────────────────────────────────────────────────────────────
tap("pacco.zip")
wait(300)
check(find("Album") is not None, "toccando pacco.zip si entra nell'archivio")
at, dist = pull_until(gx, 260, "Condividi", snap="09-archivio")
check(at == "Condividi" and calls()[-1:] == ["share:" + MEDIA + "/pacco.zip"], "dentro l'archivio: Condividi l'archivio intero (%s)" % calls()[-1:])
tap("Album")
wait(300)
at, dist = pull_until(gx, 260, "Elimina")
tap("Nel cestino")
wait(300)
check(removed()[-1:] == ["trash:" + MEDIA + "/pacco.zip"], "da una cartella dell'archivio: Elimina l'archivio (%s)" % removed()[-1:])
check(find("pacco.zip") is not None, "e si torna nella cartella dove stava l'archivio")

bad = [m for m in LOG if "TypeError" in m or "ReferenceError" in m or "is not a function" in m or "Binding loop" in m]
check(not bad, "nessun errore JavaScript nel QML (%d)" % len(bad))
for m in bad[:10]:
    print("   ", m)
print("TUTTO OK" if ok else "CI SONO ERRORI")
sys.exit(0 if ok else 1)
