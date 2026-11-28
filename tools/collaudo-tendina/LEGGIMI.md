# Banco di prova del menù a tendina (0.9.9), sul PC, con tocchi veri

PySide6 (Qt 6.11 di Fedora) carica il `app/qml/Main.qml` **vero** con i
singleton finti di `../collaudo-sync/stub/RooTree`: la cartella «Media» ha due
foto, un video, un testo e un archivio (`pacco.zip`); `VideoPlayer` è un finto
lettore (il vero è C++ con GStreamer e si prova solo sul telefono). Il dito di
QTest tira giù i visori piano, come una persona, finché si accende la voce
voluta, e lascia.

    QT_QPA_PLATFORM=offscreen python3 -I tools/collaudo-tendina/prova.py   # «TUTTO OK»

Prova: le voci (Elimina, Condividi, Apri con…, Apri dall'alto), che con un tiro
corto non si accende niente, che risalendo prima di lasciare non succede
niente, Elimina con conferma (e Annulla), la foto eliminata che esce dal
visore, il visore del testo e il lettore che si chiudono dopo Elimina, il video
che si ferma scegliendo una voce, la barra di avanzamento trascinata, e dentro
l'archivio (anche in una sua cartella) il menù riferito all'archivio intero;
nella cartella normale invece non scende niente.

Con `BANCO_SHOTS=<cartella>` salva gli scatti; con `BANCO_LOG=1` stampa i
messaggi del QML. Non prova: lo zoom delle foto (niente pinch nel banco) e il
tema Sailfish.

Il 28/11/2026 ha trovato: il disco ▶ del lettore stava fuori dalla zona che si
tira e si prendeva il dito (un tiro partito dal centro non apriva il menù); la
voce si accendeva mentre era ancora per metà sotto il bordo; Qt sposta il
contenuto oltre il bordo di metà del dito (il menù ora lo raddoppia).
