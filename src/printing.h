#pragma once
#include <QImage>
#include <QList>
#include <QString>
class QDialog;
class QPrinter;
class QWidget;
namespace flux {
constexpr int printLimit=20*1024*1024;
// Pages of a document that renders, and sheets that printing without asking
// may use for one document, copies included.
constexpr int maxPrintPages=12;
inline bool printsUnasked(qsizetype pages,int copies) {return pages>0 && copies>=1 && pages*copies<=maxPrintPages;}
// How a document from the other computer asks to be printed. The person here
// can still change everything in the print dialog.
struct PrintOptions {
    QString title;
    int copies=1;
    quint8 sides=0;          // One-sided, then two-sided on the long and the short edge.
    bool monochrome=false;
};
QList<QImage> renderPdf(const QByteArray &data);
bool paintPages(QPrinter &printer,const QList<QImage> &pages);
// The preview dialog, which deletes itself when closed. None without pages.
QDialog *previewPages(QWidget *parent,QList<QImage> pages,const PrintOptions &options={});
// Prints on the default printer here. False when there is none, it fails or
// the document needs more than maxPrintPages sheets.
bool printPages(const QList<QImage> &pages,const PrintOptions &options,QString *printer=nullptr);
}
