#pragma once
#include "link.h"

namespace flux {
// Where the session tools send their messages and get them from. Usually that
// is a connection in this process. The one before sign-in belongs to another.
class ToolChannel : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void sendTool(const QByteArray &message)=0;
    // The message received longest ago is dealt with.
    virtual void toolConsumed()=0;
    virtual void revokeTools()=0;
    // Host: nobody records this visit anymore, also once it continues.
    virtual void withdrawRecording() {revokeTools();}
    // Files have a way of their own through the connection, where they hold up
    // neither pictures nor input.
    virtual bool spacious() const {return false;}
    // Documents that both sides write together, see shareddocs.h.
    virtual void shareDocuments(bool) {}
    virtual void sendDocument(const QByteArray &,bool) {}
    virtual void documentConsumed(qsizetype) {}
    // Viewer: what the host offers now and this side understands.
    Abilities abilities() const {return shared;}
signals:
    void abilitiesChanged(flux::Abilities abilities);
    void started(flux::Config cfg,bool hosting);
    void displayAdded(int id,flux::Display display);
    void displayRemoved(int id);
    void controlRevoked();
    void extendedTools();
    void toolsChanged(int permissions);
    void toolReceived(QByteArray message);
    void finished();
    void documentsReady(bool on,QByteArray mark={}); // See Link.
    void documentReceived(QByteArray message);
protected:
    Abilities shared=0;
};
class LinkTools final : public ToolChannel {
    Q_OBJECT
public:
    LinkTools(Link *link,QObject *parent):ToolChannel(parent),link(link) {
        connect(link,&Link::started,this,&ToolChannel::started);
        connect(link,&Link::displayAdded,this,&ToolChannel::displayAdded);
        connect(link,&Link::displayRemoved,this,&ToolChannel::displayRemoved);
        // The same display somewhere else takes the place of the earlier entry.
        connect(link,&Link::displayMoved,this,&ToolChannel::displayAdded);
        connect(link,&Link::controlRevoked,this,&ToolChannel::controlRevoked);
        connect(link,&Link::extendedTools,this,&ToolChannel::extendedTools);
        connect(link,&Link::toolsChanged,this,&ToolChannel::toolsChanged);
        connect(link,&Link::toolReceived,this,&ToolChannel::toolReceived);
        connect(link,&Link::finished,this,&ToolChannel::finished);
        connect(link,&Link::documentsReady,this,&ToolChannel::documentsReady);
        connect(link,&Link::documentReceived,this,&ToolChannel::documentReceived);
        connect(link,&Link::abilitiesChanged,this,[this](Abilities abilities){shared=abilities;emit abilitiesChanged(abilities);});
    }
    void sendTool(const QByteArray &message) override {
        QMetaObject::invokeMethod(link,[l=link,message]{l->sendTool(message);},Qt::QueuedConnection);
    }
    void toolConsumed() override {QMetaObject::invokeMethod(link,&Link::toolConsumed);}
    void revokeTools() override {QMetaObject::invokeMethod(link,&Link::revokeTools);}
    void withdrawRecording() override {QMetaObject::invokeMethod(link,&Link::withdrawRecording);}
    bool spacious() const override {return link->hasLanes();}
    void shareDocuments(bool on) override {QMetaObject::invokeMethod(link,[l=link,on]{l->shareDocuments(on);});}
    void sendDocument(const QByteArray &message,bool large) override {
        QMetaObject::invokeMethod(link,[l=link,message,large]{l->sendDocument(message,large);},Qt::QueuedConnection);
    }
    void documentConsumed(qsizetype bytes) override {QMetaObject::invokeMethod(link,[l=link,bytes]{l->documentConsumed(bytes);});}
private:
    Link *const link;
};
}
