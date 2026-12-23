// Run FluxIcons from the project root after changing the launcher mark.
#include "brand.h"
#include <QBuffer>
#include <QDataStream>
#include <QSaveFile>

using namespace flux;
static QByteArray png(int n,bool inset) {
    QByteArray bytes;QBuffer target(&bytes);target.open(QIODevice::WriteOnly);
    if(!ui::appTile(n,inset).save(&target,"PNG")) qFatal("Cannot encode native icon");
    return bytes;
}
static void writeFile(const QString &name,const QByteArray &bytes) {
    QSaveFile file(name);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes)!=bytes.size() || !file.commit())
        qFatal("Native icon write failed");
}
int main(int argc,char **argv) {
    if (argc==2 && QByteArray(argv[1])=="--msix") {
        for (int n:{44,50,150}) writeFile(QString("Tile%1.png").arg(n),png(n,false));
        return 0;
    }
    const QList<int> sizes{16,20,24,32,40,48,64,128,256};
    QByteArray ico,images;QDataStream windows(&ico,QIODevice::WriteOnly);
    windows.setByteOrder(QDataStream::LittleEndian);
    windows<<quint16(0)<<quint16(1)<<quint16(sizes.size());
    for(int n:sizes) {
        auto bytes=png(n,false);
        windows<<quint8(n)<<quint8(n)<<quint16(0)<<quint16(1)<<quint16(32)<<quint32(bytes.size())
               <<quint32(6+16*sizes.size()+images.size());
        images+=bytes;
    }
    writeFile("packaging/FluxDesk.ico",ico+images);
    QByteArray content;
    for(const auto &[type,n]:QList<QPair<QByteArray,int>>{{"icp4",16},{"icp5",32},{"icp6",64},
            {"ic07",128},{"ic08",256},{"ic09",512},{"ic10",1024},{"ic11",32},{"ic12",64},{"ic13",256},{"ic14",512}}) {
        auto bytes=png(n,true);
        content+=type;QDataStream size(&content,QIODevice::Append);
        size<<quint32(bytes.size()+8);content+=bytes;
    }
    QByteArray header("icns");QDataStream size(&header,QIODevice::Append);size<<quint32(content.size()+8);
    writeFile("packaging/FluxDesk.icns",header+content);
}
