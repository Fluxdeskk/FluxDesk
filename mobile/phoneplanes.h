#pragma once
#include "phonevideo.h"
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QOpenGLWidget>

namespace flux {
// Draws decoded video with the graphics chip, in the current OpenGL context.
// OpenGL ES 3 on phones, and OpenGL 3.2 where the tests run.
class PhonePainter : protected QOpenGLExtraFunctions {
public:
    QString prepare();          // Empty, or why it does not work.
    void release();
    // `part` is what to show of the picture, from 0 to 1.
    void paint(const PhoneFrame &frame,QRectF part,bool changed);
private:
    QOpenGLShaderProgram shader;
    QOpenGLVertexArrayObject vao;
    GLuint tex[3]{};
    QSize allocated[3];
    bool paired=false;
};
// The picture of the session on a phone. It covers only what is in the window,
// because a zoomed picture is larger than a phone can draw into.
class PhonePlanes final : public QOpenGLWidget {
public:
    explicit PhonePlanes(QWidget *parent);
    ~PhonePlanes() override;
    static bool usable();
    void submit(std::shared_ptr<PhoneFrame> frame);
    std::shared_ptr<PhoneFrame> frame() const {return video;}
    void place(QRect picture,QRect window);
    bool failed=false;
protected:
    void initializeGL() override;
    void paintGL() override;
private:
    PhonePainter painter;
    std::shared_ptr<PhoneFrame> video;
    QRectF part{0,0,1,1};
    bool ready=false,dirty=false;
};
}
