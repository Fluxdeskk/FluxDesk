#include "phoneplanes.h"
#include "language.h"
#include "log.h"
#include <QOpenGLContext>
#include <QVector4D>
// Qt's headers for phones stop at OpenGL ES 2. These are the same everywhere.
#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif
#ifndef GL_RED
#define GL_RED 0x1903
#endif
#ifndef GL_RG
#define GL_RG 0x8227
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RG8
#define GL_RG8 0x822B
#endif

namespace flux {
QString PhonePainter::prepare() {
    initializeOpenGLFunctions();
    const auto *context=QOpenGLContext::currentContext();
    const auto version=context->format().version();
    if (version<(context->isOpenGLES()?std::make_pair(3,0):std::make_pair(3,2)))
        return QString("OpenGL%1 %2.%3 is too old").arg(context->isOpenGLES()?QString(" ES"):"").arg(version.first).arg(version.second);
    const QByteArray head=context->isOpenGLES()?"#version 300 es\nprecision highp float;\nprecision highp sampler2D;\n":"#version 150\n";
    const char *vertex=R"(uniform vec4 part;
out vec2 uv;
void main() {
    vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
    uv=part.xy+vec2(p.x,1.0-p.y)*part.zw;
    gl_Position=vec4(p*2.0-1.0,0.0,1.0);
})";
    // The same colors as PhoneFrame::image().
    const char *fragment=R"(uniform sampler2D planeY;
uniform sampler2D planeU;
uniform sampler2D planeV;
uniform bool paired;
uniform bool fullRange;
uniform bool older;
in vec2 uv;
out vec4 color;
void main() {
    float y=texture(planeY,uv).r;
    vec2 c=(paired ? texture(planeU,uv).rg : vec2(texture(planeU,uv).r,texture(planeV,uv).r))-vec2(128.0/255.0);
    if (!fullRange) {y=(y-16.0/255.0)*(255.0/219.0);c*=255.0/224.0;}
    if (older) color=vec4(y+1.402*c.y,y-0.344136*c.x-0.714136*c.y,y+1.772*c.x,1.0);
    else color=vec4(y+1.5748*c.y,y-0.187324*c.x-0.468124*c.y,y+1.8556*c.x,1.0);
})";
    if (!shader.addShaderFromSourceCode(QOpenGLShader::Vertex,head+vertex) ||
        !shader.addShaderFromSourceCode(QOpenGLShader::Fragment,head+fragment) || !shader.link())
        return QString("the shader does not work: %1").arg(shader.log().trimmed());
    if (!vao.create()) return QString("there is no vertex array object");
    glGenTextures(3,tex);
    for (const auto t:tex) {
        glBindTexture(GL_TEXTURE_2D,t);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    }
    return {};
}
void PhonePainter::release() {
    glDeleteTextures(3,tex);vao.destroy();shader.removeAllShaders();
    for (auto &t:tex) t=0;
    for (auto &size:allocated) size={};
}
void PhonePainter::paint(const PhoneFrame &f,QRectF part,bool changed) {
    if (paired!=f.paired) {paired=f.paired;for (auto &size:allocated) size={};}
    shader.bind();vao.bind();
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    const auto *base=reinterpret_cast<const uchar *>(f.data.constData());
    for (int i=0;i<(f.paired?2:3);++i) {
        glActiveTexture(GL_TEXTURE0+GLenum(i));glBindTexture(GL_TEXTURE_2D,tex[i]);
        const QSize size=i?QSize((f.width+1)/2,(f.height+1)/2):QSize(f.width,f.height);
        if (!changed && allocated[i]==size) continue;
        const bool two=f.paired && i;
        const GLenum format=two?GL_RG:GL_RED;
        if (allocated[i]!=size) {
            glTexImage2D(GL_TEXTURE_2D,0,two?GL_RG8:GL_R8,size.width(),size.height(),0,format,GL_UNSIGNED_BYTE,nullptr);
            allocated[i]=size;
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH,(i?f.lineC:f.lineY)/(two?2:1));
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,size.width(),size.height(),format,GL_UNSIGNED_BYTE,base+(!i?0:i==1?f.atU:f.atV));
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH,0);glPixelStorei(GL_UNPACK_ALIGNMENT,4);
    shader.setUniformValue("planeY",0);shader.setUniformValue("planeU",1);shader.setUniformValue("planeV",2);
    shader.setUniformValue("paired",int(f.paired));shader.setUniformValue("fullRange",int(f.fullRange));
    shader.setUniformValue("older",int(f.older));
    shader.setUniformValue("part",QVector4D(float(part.x()),float(part.y()),float(part.width()),float(part.height())));
    glDrawArrays(GL_TRIANGLES,0,3);
    glActiveTexture(GL_TEXTURE0);vao.release();shader.release();
}
PhonePlanes::PhonePlanes(QWidget *parent) : QOpenGLWidget(parent) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
}
PhonePlanes::~PhonePlanes() {
    if (!ready) return;
    makeCurrent();painter.release();doneCurrent();
}
bool PhonePlanes::usable() {
    static const bool found=[]{
        QOpenGLContext probe;probe.setFormat(QSurfaceFormat::defaultFormat());
        return probe.create() && probe.format().version()>=(probe.isOpenGLES()?std::make_pair(3,0):std::make_pair(3,2));
    }();
    return found;
}
void PhonePlanes::submit(std::shared_ptr<PhoneFrame> frame) {
    dirty|=frame!=video;
    video=std::move(frame);
    update();
}
void PhonePlanes::place(QRect picture,QRect window) {
    const auto seen=picture&window;
    if (picture.isEmpty() || seen.isEmpty()) {hide();return;}
    part={double(seen.x()-picture.x())/picture.width(),double(seen.y()-picture.y())/picture.height(),
          double(seen.width())/picture.width(),double(seen.height())/picture.height()};
    setGeometry(seen);show();update();
}
void PhonePlanes::initializeGL() {
    // Also runs again when the system took the context away in the background.
    const auto why=painter.prepare();
    ready=why.isEmpty();failed=!ready;dirty=true;
    if (failed) qCWarning(lcVideo).noquote()<<"Pictures are drawn by the processor, because"<<why+".";
}
void PhonePlanes::paintGL() {
    if (ready && video) painter.paint(*video,part,std::exchange(dirty,false));
}
}
