#ifdef _WIN32
#include <d3d11.h>
#include <windows.data.pdf.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Data.Pdf.h>
#elif defined(__APPLE__)
#include <CoreGraphics/CoreGraphics.h>
#else
#include <QPdfDocument>
#include <QBuffer>
#endif
#include "printing.h"
#include "language.h"
#include "log.h"
#include <QApplication>
#include <QPainter>
#include <QPrintPreviewDialog>
#include <QPrinter>
#include <QPrinterInfo>

namespace flux {
namespace {
constexpr int maxPages=maxPrintPages, edge=1800;
QSize dimensions(double width,double height) {
    if (!(width>=1 && height>=1 && width<=100000 && height<=100000)) return {};
    auto s=QSizeF(width,height).scaled(edge,edge,Qt::KeepAspectRatio).toSize();
    return s.isEmpty()?QSize():s;
}
// Only what the document asks for. Everything else keeps the defaults of the
// printer here, such as its usual two-sided setting.
void apply(QPrinter &printer,const PrintOptions &options) {
    if (!options.title.isEmpty()) printer.setDocName(options.title);
    if (options.copies>1) printer.setCopyCount(qMin(options.copies,99));
    if (options.sides==1) printer.setDuplex(QPrinter::DuplexLongSide);
    if (options.sides==2) printer.setDuplex(QPrinter::DuplexShortSide);
    if (options.monochrome) printer.setColorMode(QPrinter::GrayScale);
}
}
QList<QImage> renderPdf(const QByteArray &data) {
    // Why a document cannot be shown, never what it holds.
    const auto fail=[&data](const QString &why){
        qCWarning(lcPrint).noquote()<<QString("Could not render a PDF of %1: %2.").arg(Log::size(data.size()),why);
        return QList<QImage>();
    };
    if (data.size()>printLimit) return fail(tr("it is larger than %1").arg(Log::size(printLimit)));
    if (!data.startsWith("%PDF-")) return fail(tr("it does not start like a PDF"));
    QList<QImage> pages;
#ifdef _WIN32
    // Called on a pool thread. WinRT asynchronous operations must never
    // block the UI apartment. The document and rendered pages stay in RAM.
    using namespace winrt::Windows::Storage::Streams;
    using namespace winrt::Windows::Data::Pdf;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        // What it keeps belongs to a library that may be unloaded after this.
        struct Apartment {~Apartment(){winrt::clear_factory_cache();winrt::uninit_apartment();}} apartment;
        InMemoryRandomAccessStream input;
        DataWriter writer(input);
        auto *start=reinterpret_cast<const uint8_t *>(data.constData());
        writer.WriteBytes({start,start+data.size()});
        writer.StoreAsync().get();writer.DetachStream();input.Seek(0);
        auto doc=PdfDocument::LoadFromStreamAsync(input).get();
        if (doc.PageCount()>maxPages) return fail(tr("it has %1 pages, more than %2").arg(doc.PageCount()).arg(maxPages));
        // Own a software device for the lifetime of this job. The default
        // WinRT renderer retained a display driver until process detach,
        // causing an AMD driver failure when closing after a print preview.
        winrt::com_ptr<ID3D11Device> device;
        winrt::com_ptr<ID3D11DeviceContext> context;
        winrt::check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,context.put()));
        winrt::com_ptr<IPdfRendererNative> renderer;
        winrt::check_hresult(PdfCreateRenderer(device.as<IDXGIDevice>().get(),renderer.put()));
        for (unsigned i=0;i<doc.PageCount();++i) {
            auto page=doc.GetPage(i);
            auto size=dimensions(page.Size().Width,page.Size().Height);
            if (size.isEmpty()) return fail(tr("page %1 has an unusable size").arg(i+1));
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width=size.width();desc.Height=size.height();
            desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
            desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
            winrt::com_ptr<ID3D11Texture2D> surface,copy;
            winrt::check_hresult(device->CreateTexture2D(&desc,nullptr,surface.put()));
            auto options=PdfRenderParams(sc_PdfRenderParamsDefaultSrcRect,desc.Width,desc.Height);
            winrt::check_hresult(renderer->RenderPageToSurface(page.as<::IUnknown>().get(),
                surface.as<IDXGISurface>().get(),POINT{},&options));
            page.Close();
            desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            winrt::check_hresult(device->CreateTexture2D(&desc,nullptr,copy.put()));
            context->CopyResource(copy.get(),surface.get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            winrt::check_hresult(context->Map(copy.get(),0,D3D11_MAP_READ,0,&mapped));
            auto image=QImage(static_cast<uchar *>(mapped.pData),size.width(),size.height(),mapped.RowPitch,QImage::Format_RGB32).copy();
            context->Unmap(copy.get(),0);
            if (image.isNull()) return fail(tr("page %1 could not be copied").arg(i+1));
            pages.append(std::move(image));
        }
    } catch (const winrt::hresult_error &e) {
        return fail(tr("Windows reported %1").arg(Log::systemError(int32_t(e.code()))));
    } catch (...) {return fail(tr("Windows could not render it"));}
#elif defined(__APPLE__)
    auto bytes=CFDataCreateWithBytesNoCopy(nullptr,reinterpret_cast<const UInt8 *>(data.constData()),data.size(),kCFAllocatorNull);
    if (!bytes) return {};
    auto provider=CGDataProviderCreateWithCFData(bytes);CFRelease(bytes);
    if (!provider) return {};
    auto doc=CGPDFDocumentCreateWithProvider(provider);CGDataProviderRelease(provider);
    if (!doc) return fail(tr("it is not a readable PDF"));
    const auto count=CGPDFDocumentGetNumberOfPages(doc);
    if (count<=maxPages && CGPDFDocumentIsUnlocked(doc)) for (size_t i=1;i<=count;++i) {
        auto page=CGPDFDocumentGetPage(doc,i);if (!page) break;
        auto r=CGPDFPageGetBoxRect(page,kCGPDFCropBox);
        auto size=dimensions(r.size.width,r.size.height);
        if (size.isEmpty()) break;
        if (CGPDFPageGetRotationAngle(page)%180) size.transpose();
        QImage image(size,QImage::Format_RGB32);image.fill(Qt::white);
        auto rgb=CGColorSpaceCreateDeviceRGB();
        auto ctx=CGBitmapContextCreate(image.bits(),image.width(),image.height(),8,image.bytesPerLine(),rgb,
                                       kCGImageAlphaNoneSkipFirst|kCGBitmapByteOrder32Host);
        CGColorSpaceRelease(rgb);if (!ctx) break;
        auto target=CGRectMake(0,0,image.width(),image.height());
        CGContextConcatCTM(ctx,CGPDFPageGetDrawingTransform(page,kCGPDFCropBox,target,0,true));
        CGContextDrawPDFPage(ctx,page);CGContextRelease(ctx);pages.append(std::move(image));
    }
    const bool unlocked=CGPDFDocumentIsUnlocked(doc);
    CGPDFDocumentRelease(doc);
    if (pages.size()!=count || !count)
        return fail(count>size_t(maxPages)?tr("it has %1 pages, more than %2").arg(count).arg(maxPages):!unlocked?QString("it is encrypted"):
                    !count?tr("it has no pages"):tr("page %1 could not be drawn").arg(pages.size()+1));
#else
    QBuffer buffer;buffer.setData(data);
    if (!buffer.open(QIODevice::ReadOnly)) return {};
    QPdfDocument doc(nullptr);
    doc.load(&buffer);
    if (doc.status()!=QPdfDocument::Status::Ready) return fail(tr("it is not a readable PDF (QPdfDocument error %1)").arg(int(doc.error())));
    if (doc.pageCount()>maxPages) return fail(tr("it has %1 pages, more than %2").arg(doc.pageCount()).arg(maxPages));
    for (int i=0;i<doc.pageCount();++i) {
        const auto points=doc.pagePointSize(i);
        auto size=dimensions(points.width(),points.height());
        if (size.isEmpty()) return fail(tr("page %1 has an unusable size").arg(i+1));
        auto image=doc.render(i,size);
        if (image.size()!=size) return fail(tr("page %1 could not be drawn").arg(i+1));
        pages.append(std::move(image));
    }
#endif
    return pages;
}
bool paintPages(QPrinter &printer,const QList<QImage> &pages) {
    if (pages.isEmpty()) return false;
    const auto failed=[&printer](const QString &what){
        qCWarning(lcPrint).noquote()<<QString("Could not %1 on the printer \"%2\".").arg(what,printer.printerName());
        return false;
    };
    QPainter painter;
    if (!painter.begin(&printer)) return failed(tr("start printing"));
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QRect area=printer.pageRect(QPrinter::DevicePixel).toRect();
    for (int i=0;i<pages.size();++i) {
        if (i && !printer.newPage()) return failed(tr("start page %1 of %2").arg(i+1).arg(pages.size()));
        auto image=pages.at(i);
        if (image.isNull()) return false;
        if ((area.width()>area.height())!=(image.width()>image.height())) image=image.transformed(QTransform().rotate(90));
        QRect r(QPoint(),image.size().scaled(area.size(),Qt::KeepAspectRatio));
        r.moveCenter(QRect(QPoint(),area.size()).center());painter.drawImage(r,image);
    }
    return painter.end() || failed(tr("finish printing"));
}
QDialog *previewPages(QWidget *parent,QList<QImage> pages,const PrintOptions &options) {
    if (pages.isEmpty()) return nullptr;
    // The dialog borrows the printer. Delete it once the dialog and its
    // children are gone.
    auto *printer=new QPrinter;
    apply(*printer,options);
    auto *dialog=new QPrintPreviewDialog(printer,parent);
    QObject::connect(dialog,&QObject::destroyed,qApp,[printer]{delete printer;},Qt::QueuedConnection);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(options.title.isEmpty()?tr("FluxDesk · Local print preview"):"FluxDesk · "+options.title);
    QObject::connect(dialog,&QPrintPreviewDialog::paintRequested,dialog,[pages=std::move(pages)](QPrinter *p){
        paintPages(*p,pages);
    });
    dialog->resize(820,640);dialog->open();
    return dialog;
}
bool printPages(const QList<QImage> &pages,const PrintOptions &options,QString *name) {
    const auto target=QPrinterInfo::defaultPrinter();
    if (target.isNull()) {
        qCInfo(lcPrint)<<"This computer has no default printer, so the document opens in the print preview.";
        return false;
    }
    if (!printsUnasked(pages.size(),options.copies)) return false;
    QPrinter printer(target,QPrinter::HighResolution);
    apply(printer,options);
    if (name) *name=target.description().isEmpty()?target.printerName():target.description();
    if (!printer.isValid()) {
        qCWarning(lcPrint).noquote()<<QString("The default printer \"%1\" cannot be used, so the document opens in the print preview.")
            .arg(target.printerName());
        return false;
    }
    return paintPages(printer,pages);
}
}
