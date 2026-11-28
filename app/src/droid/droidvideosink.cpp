#include "droidvideosink.h"

#include <QMatrix4x4>
#include <QSGRenderNode>
#include <cstring>

// EGL/GLES PRIMA di droidmedia.h: droidmedia ridefinisce EGLDisplay/EGLSyncKHR
// come void* (identici a quelli di EGL, quindi innocui se questi vengono prima)
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

extern "C" {
#include <droidmedia.h>
}

// ── lo stato condiviso fra l'elemento (thread dell'interfaccia e del decoder)
//    e il nodo (thread di disegno) ──────────────────────────────────────────────
struct DroidVideoSink::SinkState
{
    QMutex mutex;
    _DroidMediaBuffer *pending = nullptr;   // il più nuovo, in attesa del disegno
    _DroidMediaBuffer *current = nullptr;   // quello dentro l'EGLImage in vista
    void *currentImage = nullptr;           // EGLImageKHR di current
    std::vector<void *> deadImages;         // EGLImage da distruggere sul thread di disegno
    std::vector<_DroidMediaBuffer *> retired; // da buttare dopo deadImages
    // reset() con clearPicture: non si disegna niente finché non arriva un
    // fotogramma nuovo (in RooTheater: l'ultimo fotogramma del video di prima,
    // ruotato secondo quello nuovo, ricompariva capovolto)
    bool cleared = false;

    void destroyRetired()
    {
        std::vector<_DroidMediaBuffer *> r;
        {
            QMutexLocker l(&mutex);
            r.swap(retired);
        }
        for (_DroidMediaBuffer *b : r)
            droid_media_buffer_destroy(b);
    }
};

namespace {

PFNEGLCREATEIMAGEKHRPROC pEglCreateImageKHR = nullptr;
PFNEGLDESTROYIMAGEKHRPROC pEglDestroyImageKHR = nullptr;
PFNGLEGLIMAGETARGETTEXTURE2DOESPROC pGlEGLImageTargetTexture2DOES = nullptr;

bool resolveEglExt()
{
    if (!pEglCreateImageKHR) {
        pEglCreateImageKHR = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
        pEglDestroyImageKHR = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
        pGlEGLImageTargetTexture2DOES = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    }
    return pEglCreateImageKHR && pEglDestroyImageKHR && pGlEGLImageTargetTexture2DOES;
}

// lo shader di RooTheater: il campionatore esterno fa YUV→RGB e piastrelle
const char *kVertex =
    "attribute highp vec4 aVertex;\n"
    "attribute highp vec2 aTexCoord;\n"
    "uniform highp mat4 uMatrix;\n"
    "varying highp vec2 vTexCoord;\n"
    "void main() {\n"
    "    gl_Position = uMatrix * aVertex;\n"
    "    vTexCoord = aTexCoord;\n"
    "}\n";
const char *kFragment =
    "#extension GL_OES_EGL_image_external : require\n"
    "uniform samplerExternalOES uTex;\n"
    "uniform lowp float uOpacity;\n"
    "varying highp vec2 vTexCoord;\n"
    "void main() {\n"
    "    gl_FragColor = texture2D(uTex, vTexCoord) * uOpacity;\n"
    "}\n";

GLuint compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetShaderInfoLog(s, sizeof(log) - 1, nullptr, log);
        qWarning("DroidVideoSink: shader non compilato: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

// Il nodo che disegna: tutto il lavoro EGL/GL sta qui, sul thread di disegno,
// col contesto OpenGL di Qt corrente (QSGRenderNode con l'RHI OpenGL).
class FrameNode : public QSGRenderNode
{
public:
    explicit FrameNode(std::shared_ptr<DroidVideoSink::SinkState> st) : m_st(std::move(st)) {}
    ~FrameNode() override { releaseResources(); }

    // dati copiati da updatePaintNode (l'interfaccia è ferma in quel momento)
    float itemW = 0, itemH = 0;

    StateFlags changedStates() const override { return BlendState | ScissorState | StencilState; }
    RenderingFlags flags() const override { return BoundedRectRendering; }
    QRectF rect() const override { return QRectF(0, 0, itemW, itemH); }

    void releaseResources() override
    {
        // le immagini (anche quella in vista) e poi i buffer ritirati, sotto il
        // lucchetto come render()
        QMutexLocker guard(&m_st->mutex);
        std::vector<void *> dead;
        dead.swap(m_st->deadImages);
        if (m_st->currentImage) {
            dead.push_back(m_st->currentImage);
            m_st->currentImage = nullptr;
        }
        if (pEglDestroyImageKHR && eglGetCurrentContext() != EGL_NO_CONTEXT)
            for (void *img : dead)
                pEglDestroyImageKHR(eglGetCurrentDisplay(), img);
        destroyRetiredLocked();
        guard.unlock();
        if (eglGetCurrentContext() != EGL_NO_CONTEXT) {
            if (m_texture) glDeleteTextures(1, &m_texture);
            if (m_vbo) glDeleteBuffers(1, &m_vbo);
            if (m_program) glDeleteProgram(m_program);
        }
        m_texture = m_vbo = m_program = 0;
    }

    void render(const RenderState *state) override
    {
        // ⛔ 28/11 (POCO, SIGSEGV chiudendo l'app col video che va): in Qt 6
        //   render() gira IN PARALLELO all'interfaccia (in RooTheater, Qt 5, lo
        //   scambio stava nella sincronizzazione, a interfaccia ferma). reset()
        //   restituiva i buffer e il decoder veniva distrutto mentre qui se ne
        //   prendeva uno e lo si legava: poi lo si restituiva a un decoder morto.
        //   Ora tutto il lavoro sui buffer avviene sotto lo stesso lucchetto di
        //   reset()/presentBuffer(): un reset aspetta la fine del disegno, e dopo
        //   il reset qui non c'è più nessun buffer del decoder vecchio.
        QMutexLocker guard(&m_st->mutex);
        EGLDisplay dpy = eglGetCurrentDisplay();
        _DroidMediaBuffer *newBuf = m_st->pending;
        m_st->pending = nullptr;
        bool cleared = m_st->cleared;
        std::vector<void *> dead;
        dead.swap(m_st->deadImages);
        if (!resolveEglExt() || !ensureGl()) {
            if (newBuf)
                droid_media_buffer_release(newBuf, dpy, nullptr);
            return;
        }
        for (void *img : dead)
            pEglDestroyImageKHR(dpy, img);
        destroyRetiredLocked();   // le immagini che li usavano non ci sono più

        if (newBuf) {
            DroidMediaBufferInfo info;
            std::memset(&info, 0, sizeof(info));
            droid_media_buffer_get_info(newBuf, &info);
            if (info.width > 0 && info.height > 0) {
                m_srcW = info.width;
                m_srcH = info.height;
                m_cropL = float(info.crop_rect.left) / info.width;
                m_cropR = float(info.crop_rect.right) / info.width;
                m_cropT = float(info.crop_rect.top) / info.height;
                m_cropB = float(info.crop_rect.bottom) / info.height;
            }
            EGLint attrs[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
            EGLImageKHR img = pEglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                                                 (EGLClientBuffer)newBuf, attrs);
            if (img == EGL_NO_IMAGE_KHR) {
                qWarning("DroidVideoSink: eglCreateImageKHR non riuscito (0x%x)", eglGetError());
                droid_media_buffer_release(newBuf, dpy, nullptr);
            } else {
                glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_texture);
                pGlEGLImageTargetTexture2DOES(GL_TEXTURE_EXTERNAL_OES, (GLeglImageOES)img);
                void *oldImg = m_st->currentImage;
                _DroidMediaBuffer *oldBuf = m_st->current;
                m_st->currentImage = img;
                m_st->current = newBuf;
                m_st->cleared = cleared = false;
                m_hasPicture = true;
                if (oldImg) pEglDestroyImageKHR(dpy, oldImg);
                if (oldBuf) droid_media_buffer_release(oldBuf, dpy, nullptr);
            }
        }
        if (cleared)
            m_hasPicture = false;
        if (!m_hasPicture)
            return;   // niente da disegnare (prima del primo fotogramma o dopo uno stop)
        guard.unlock();   // da qui in poi solo GL sulla texture, niente buffer

        // il riquadro visibile (ritagliato) dentro l'elemento, con le proporzioni
        const float cw = (m_cropR - m_cropL) * m_srcW, ch = (m_cropB - m_cropT) * m_srcH;
        if (itemW <= 0 || itemH <= 0 || cw <= 0 || ch <= 0)
            return;
        const float aspect = cw / ch;
        float tw = itemW, th = itemW / aspect;
        if (th > itemH) { th = itemH; tw = itemH * aspect; }
        const float x0 = (itemW - tw) / 2, y0 = (itemH - th) / 2, x1 = x0 + tw, y1 = y0 + th;
        // striscia di triangoli: in alto a sinistra, in basso a sinistra, in alto a
        // destra, in basso a destra; l'origine del buffer Android è in alto
        const GLfloat v[] = {
            x0, y0, m_cropL, m_cropT,
            x0, y1, m_cropL, m_cropB,
            x1, y0, m_cropR, m_cropT,
            x1, y1, m_cropR, m_cropB,
        };

        glUseProgram(m_program);
        const QMatrix4x4 m = *projectionMatrix() * *matrix();
        glUniformMatrix4fv(m_uMatrix, 1, GL_FALSE, m.constData());
        glUniform1f(m_uOpacity, GLfloat(inheritedOpacity()));
        glUniform1i(m_uTex, 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_texture);
        glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STREAM_DRAW);
        glVertexAttribPointer(m_aVertex, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), nullptr);
        glVertexAttribPointer(m_aTexCoord, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
                              reinterpret_cast<const void *>(2 * sizeof(GLfloat)));
        glEnableVertexAttribArray(m_aVertex);
        glEnableVertexAttribArray(m_aTexCoord);
        // come nell'esempio «customrendernode» di Qt: lo stato che conta per noi
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        if (state->scissorEnabled()) {
            glEnable(GL_SCISSOR_TEST);
            const QRect r = state->scissorRect();
            glScissor(r.x(), r.y(), r.width(), r.height());
        } else {
            glDisable(GL_SCISSOR_TEST);
        }
        if (state->stencilEnabled()) {
            glEnable(GL_STENCIL_TEST);
            glStencilFunc(GL_EQUAL, state->stencilValue(), 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
        } else {
            glDisable(GL_STENCIL_TEST);
        }
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisableVertexAttribArray(m_aVertex);
        glDisableVertexAttribArray(m_aTexCoord);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }

private:
    // col lucchetto già preso
    void destroyRetiredLocked()
    {
        for (_DroidMediaBuffer *b : m_st->retired)
            droid_media_buffer_destroy(b);
        m_st->retired.clear();
    }

    bool ensureGl()
    {
        if (m_program)
            return true;
        const GLuint vs = compile(GL_VERTEX_SHADER, kVertex), fs = compile(GL_FRAGMENT_SHADER, kFragment);
        if (!vs || !fs)
            return false;
        m_program = glCreateProgram();
        glAttachShader(m_program, vs);
        glAttachShader(m_program, fs);
        glBindAttribLocation(m_program, 0, "aVertex");
        glBindAttribLocation(m_program, 1, "aTexCoord");
        glLinkProgram(m_program);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok = 0;
        glGetProgramiv(m_program, GL_LINK_STATUS, &ok);
        if (!ok) {
            qWarning("DroidVideoSink: programma GL non collegato");
            glDeleteProgram(m_program);
            m_program = 0;
            return false;
        }
        m_aVertex = 0;
        m_aTexCoord = 1;
        m_uMatrix = glGetUniformLocation(m_program, "uMatrix");
        m_uOpacity = glGetUniformLocation(m_program, "uOpacity");
        m_uTex = glGetUniformLocation(m_program, "uTex");
        glGenBuffers(1, &m_vbo);
        glGenTextures(1, &m_texture);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_texture);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        return true;
    }

    std::shared_ptr<DroidVideoSink::SinkState> m_st;
    GLuint m_program = 0, m_vbo = 0, m_texture = 0;
    GLint m_uMatrix = -1, m_uOpacity = -1, m_uTex = -1;
    GLuint m_aVertex = 0, m_aTexCoord = 1;
    bool m_hasPicture = false;   // la texture contiene un fotogramma
    int m_srcW = 0, m_srcH = 0;
    float m_cropL = 0, m_cropT = 0, m_cropR = 1, m_cropB = 1;
};

} // namespace

DroidVideoSink::DroidVideoSink(QQuickItem *parent)
    : QQuickItem(parent), m_state(std::make_shared<SinkState>())
{
    setFlag(ItemHasContents, true);
}

DroidVideoSink::~DroidVideoSink()
{
    // i buffer tornano al decoder; le immagini le distrugge il nodo (che
    // condivide lo stato) sul thread di disegno, e dopo di loro i buffer ritirati
    reset();
}

void DroidVideoSink::presentBuffer(_DroidMediaBuffer *buffer)
{
    _DroidMediaBuffer *drop = nullptr;
    {
        QMutexLocker l(&m_state->mutex);
        drop = m_state->pending;
        m_state->pending = buffer;
    }
    if (drop)
        droid_media_buffer_release(drop, nullptr, nullptr);   // mai disegnato: niente fence
    QMetaObject::invokeMethod(this, "requestUpdate", Qt::QueuedConnection);
}

void DroidVideoSink::reset(bool clearPicture)
{
    _DroidMediaBuffer *p, *c;
    {
        QMutexLocker l(&m_state->mutex);
        p = m_state->pending;
        m_state->pending = nullptr;
        c = m_state->current;
        m_state->current = nullptr;
        // il buffer torna al decoder ORA (prima che il decoder muoia) e la sua
        // immagine va distrutta dal nodo; la texture però tiene l'ultimo
        // fotogramma (EGL: resta valida finché non la si rilega), quindi con
        // clearPicture=false la figura resta in vista durante un salto
        if (m_state->currentImage) {
            m_state->deadImages.push_back(m_state->currentImage);
            m_state->currentImage = nullptr;
        }
        if (clearPicture)
            m_state->cleared = true;
    }
    if (p) droid_media_buffer_release(p, nullptr, nullptr);
    if (c) droid_media_buffer_release(c, nullptr, nullptr);
    QMetaObject::invokeMethod(this, "requestUpdate", Qt::QueuedConnection);
}

void DroidVideoSink::retireBuffers(const std::vector<_DroidMediaBuffer *> &buffers)
{
    if (buffers.empty())
        return;
    bool now;
    {
        QMutexLocker l(&m_state->mutex);
        m_state->retired.insert(m_state->retired.end(), buffers.begin(), buffers.end());
        now = m_state->deadImages.empty() && !m_state->currentImage;
    }
    if (now)
        m_state->destroyRetired();
    else
        QMetaObject::invokeMethod(this, "requestUpdate", Qt::QueuedConnection);
}

QSGNode *DroidVideoSink::updatePaintNode(QSGNode *old, UpdatePaintNodeData *)
{
    auto *node = static_cast<FrameNode *>(old);
    if (!node)
        node = new FrameNode(m_state);
    node->itemW = float(width());
    node->itemH = float(height());
    node->markDirty(QSGNode::DirtyMaterial);
    return node;
}
