# Il lettore video hardware, preso da RooTheater (0.9.9, 28/11/2026)

Su richiesta dell'utente («abbiamo già RooTheater, possiamo prendere molto da
lui») il lettore video di RooTree usa il motore hardware di RooTheater, già
collaudato sul POCO: ffmpeg legge il contenitore, il decoder del telefono
(droidmedia, OMX/Codec2 via libhybris) decodifica, il fotogramma si disegna
senza copie, l'audio (ffmpeg + libswresample) va a PulseAudio ed è l'orologio
a cui si aggancia il video.

| File | Da RooTheater | Cosa è cambiato |
|---|---|---|
| `droidcodec.*` | `src/media/DroidCodec.*` | niente |
| `droidcodecbackend.*` | `src/media/DroidCodecBackend.*` | tolti `VideoSurface` (il ramo libVLC) e le opzioni di rete di `MediaProbe` (RooTree apre solo file locali); aggiunta la lettura di misura e rotazione del video dal contenitore (`videoInfoChanged`: in RooTheater la faceva `MediaProbe`), nome dell'app per PulseAudio; niente `Q_PROPERTY` col puntatore alla superficie (in Qt 6 moc vuole il tipo completo) |
| `droidvideosink.*` | `src/media/DroidVideoSink.*` | **rifatto per Qt 6**: il grafo della scena va per RHI e un `QSGMaterial` con uno shader `samplerExternalOES` scritto a mano non c'è più; ora è un `QSGRenderNode` che riceve il contesto OpenGL e disegna con lo stesso shader. Lo stato sta in un `SinkState` condiviso col nodo (thread di disegno). Stesse regole di RooTheater sui buffer: restituire quelli tenuti prima che il decoder muoia, distruggere le EGLImage sul thread di disegno, buttare i riferimenti di `buffer_created` (`droid_media_buffer_destroy`) solo dopo le immagini |

Il resto lo fa `../videoplayer.cpp`: prova sempre prima l'hardware; se il
decoder del telefono non prende il file (codec non mappato, `is_supported`
falso) o si rompe, passa da solo a GStreamer in software e riparte da dove si
era. Durante il trascinamento della barra non salta (ogni salto riavvia il
decoder, e quello MediaTek non regge riavvii ravvicinati: RooTheater li
distanzia di 2 s), salta al rilascio.

ffmpeg: le librerie statiche PIC di RooTheater (`../../RooTheater/ffmpeg/<arch>/lib`,
`FFMPEG_DIR` in CMake), LGPL-3.0 senza encoder: vedi `NOTICE.md`.
`main.cpp` mette `PULSE_PROP=media.role=x-maemo` (pa_simple non ha un proplist
suo: senza il ruolo il volume del telefono non comanda il flusso) e chiede
l'API grafica OpenGL a Qt Quick.

Da provare sul telefono (il 28/11 il POCO non era raggiungibile): che
droidmedia si accenda dentro RooTree (in RooTheater serve la sessione dell'app,
da ssh no), il disegno del `QSGRenderNode` con l'RHI OpenGL, la rotazione dei
video della fotocamera, il ripiego su GStreamer.
