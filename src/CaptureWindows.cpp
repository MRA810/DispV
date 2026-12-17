#include "CaptureWindows.h"
#include <algorithm>
#include <cstring>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <vector>
#include <windows.h>

namespace {
template <class T> class Com {
public:
    Com() = default;
    ~Com() { reset(); }
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    void reset() {
        if (p) p->Release();
        p = nullptr;
    }
    T **put() {
        reset();
        return &p;
    }
    template <class U> HRESULT as(U **out) const { return p->QueryInterface(__uuidof(U), reinterpret_cast<void **>(out)); }
    T *operator->() const { return p; }
    T *get() const { return p; }
    explicit operator bool() const { return p; }

private:
    T *p = nullptr;
};

struct Pointer {
    bool visible = false;
    POINT pos{};
    DXGI_OUTDUPL_POINTER_SHAPE_INFO info{};
    std::vector<BYTE> shape;
};

void drawPointer(AVFrame *f, const Pointer &c) {
    if (!c.visible || c.shape.empty()) return;
    const bool mono = c.info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
    const int w = int(c.info.Width), h = int(c.info.Height) / (mono ? 2 : 1), pitch = int(c.info.Pitch);
    if (size_t(pitch) * c.info.Height > c.shape.size()) return;
    for (int y = std::max(0, -int(c.pos.y)); y < h && c.pos.y + y < f->height; ++y) {
        auto *row = reinterpret_cast<uint32_t *>(f->data[0] + (c.pos.y + y) * f->linesize[0]);
        for (int x = std::max(0, -int(c.pos.x)); x < w && c.pos.x + x < f->width; ++x) {
            uint32_t &dst = row[c.pos.x + x];
            if (mono) {
                const BYTE bit = BYTE(0x80 >> (x & 7));
                const bool keep = c.shape[size_t(y * pitch + x / 8)] & bit;
                const bool flip = c.shape[size_t((y + h) * pitch + x / 8)] & bit;
                dst = (keep ? dst : 0) ^ (flip ? 0x00FFFFFF : 0);
                continue;
            }
            uint32_t src;
            memcpy(&src, &c.shape[size_t(y * pitch + x * 4)], 4);
            const uint32_t a = src >> 24;
            if (c.info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
                dst = a ? dst ^ (src & 0x00FFFFFF) : src;
                continue;
            }
            uint32_t out = 0;
            for (int s = 0; s < 24; s += 8) {
                const uint32_t v = (((src >> s) & 255) * a + ((dst >> s) & 255) * (255 - a) + 127) / 255;
                out |= v << s;
            }
            dst = out;
        }
    }
}

bool findOutput(const std::wstring &name, Com<IDXGIAdapter1> &adapter, Com<IDXGIOutput1> &output) {
    Com<IDXGIFactory1> factory; // new each time, so that it sees new monitors
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(factory.put())))) return false;
    for (UINT a = 0; factory->EnumAdapters1(a, adapter.put()) == S_OK; ++a) {
        Com<IDXGIOutput> o;
        for (UINT i = 0; adapter->EnumOutputs(i, o.put()) == S_OK; ++i) {
            DXGI_OUTPUT_DESC d{};
            if (SUCCEEDED(o->GetDesc(&d)) && name == d.DeviceName) return SUCCEEDED(o.as(output.put()));
        }
    }
    return false;
}
} // namespace

Capture *Capture::create(FrameMailbox &out) { return new CaptureWindows(out); }

QList<MonitorInfo> Capture::monitors() {
    QList<MonitorInfo> l;
    Com<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(factory.put())))) return l;
    Com<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, adapter.put()) == S_OK; ++a) {
        Com<IDXGIOutput> o;
        for (UINT i = 0; adapter->EnumOutputs(i, o.put()) == S_OK; ++i) {
            DXGI_OUTPUT_DESC d{};
            if (FAILED(o->GetDesc(&d)) || !d.AttachedToDesktop) continue;
            const RECT &r = d.DesktopCoordinates;
            const QString id = QString::fromWCharArray(d.DeviceName);
            l.append({id, QObject::tr("Display %1 (%2 × %3)").arg(QString(id).remove("\\\\.\\DISPLAY"))
                              .arg(r.right - r.left).arg(r.bottom - r.top),
                      QSize(r.right - r.left, r.bottom - r.top), 60});
        }
    }
    return l;
}

CaptureWindows::CaptureWindows(FrameMailbox &out) : Capture(out) {
    connect(&m_display, &VirtualDisplayWindows::ready, this, &CaptureWindows::startThread);
    connect(&m_display, &VirtualDisplayWindows::failed, this, &Capture::failed);
}

void CaptureWindows::start(const CaptureRequest &req) {
    stop();
    m_req = req;
    if (req.extend)
        m_display.start(req.size, req.fps);
    else
        startThread(req.monitor);
}

void CaptureWindows::startThread(const QString &device) {
    m_stop = false;
    m_thread = std::thread([this, d = device.toStdWString()] { run(d); });
}

void CaptureWindows::stop() {
    m_stop = true;
    if (m_thread.joinable()) m_thread.join();
    m_display.stop();
}

void CaptureWindows::run(const std::wstring &name) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    auto fail = [this](const QString &why) {
        QMetaObject::invokeMethod(this, [this, why] { emit failed(why); }, Qt::QueuedConnection);
    };
    int attempts = 0;
    bool worked = false; // allow longer once it has worked, e.g. for a lock screen
    while (!m_stop) {
        // Set up again after mode changes, lock screens and administrator prompts.
        if (attempts > 0) Sleep(250);
        if (++attempts > (worked ? 1200 : 24))
            return fail(tr("Windows is not allowing this screen to be captured. On a laptop with two graphics "
                           "chips, open Settings > Display > Graphics, add DispV and choose Power saving."));
        Com<IDXGIAdapter1> adapter;
        Com<IDXGIOutput1> output;
        if (!findOutput(name, adapter, output)) continue;
        Com<ID3D11Device> device;
        Com<ID3D11DeviceContext> context;
        if (FAILED(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, device.put(), nullptr, context.put())))
            continue;
        Com<IDXGIOutputDuplication> dup;
        if (FAILED(output->DuplicateOutput(device.get(), dup.put()))) continue;

        Com<ID3D11Texture2D> staging;
        D3D11_TEXTURE2D_DESC desc{};
        Pointer pointer;
        while (!m_stop) {
            DXGI_OUTDUPL_FRAME_INFO info{};
            Com<IDXGIResource> resource;
            const HRESULT hr = dup->AcquireNextFrame(100, &info, resource.put());
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
            if (FAILED(hr)) break;
            attempts = 1;
            worked = true;
            bool changed = false;
            if (info.LastPresentTime.QuadPart != 0 || !staging) {
                Com<ID3D11Texture2D> texture;
                if (SUCCEEDED(resource.as(texture.put()))) {
                    if (!staging) {
                        texture->GetDesc(&desc);
                        desc.BindFlags = 0;
                        desc.MiscFlags = 0;
                        desc.MipLevels = desc.ArraySize = 1;
                        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                        desc.Usage = D3D11_USAGE_STAGING;
                        device->CreateTexture2D(&desc, nullptr, staging.put());
                    }
                    if (staging) {
                        context->CopyResource(staging.get(), texture.get());
                        changed = true;
                    }
                }
            }
            if (info.LastMouseUpdateTime.QuadPart != 0) {
                pointer.visible = info.PointerPosition.Visible;
                pointer.pos = info.PointerPosition.Position;
                changed |= m_req.cursor;
            }
            if (info.PointerShapeBufferSize > 0) {
                pointer.shape.resize(info.PointerShapeBufferSize);
                UINT used = 0;
                if (FAILED(dup->GetFramePointerShape(UINT(pointer.shape.size()), pointer.shape.data(), &used, &pointer.info)))
                    pointer.shape.clear();
            }
            dup->ReleaseFrame();
            if (!changed || !staging) continue;

            D3D11_MAPPED_SUBRESOURCE map{};
            if (FAILED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &map))) break;
            if (FramePtr f = m_out.blank(int(desc.Width), int(desc.Height))) {
                for (UINT y = 0; y < desc.Height; ++y)
                    memcpy(f->data[0] + int(y) * f->linesize[0], static_cast<const BYTE *>(map.pData) + size_t(y) * map.RowPitch,
                           size_t(desc.Width) * 4);
                if (m_req.cursor) drawPointer(f.get(), pointer);
                m_out.publish(std::move(f));
            }
            context->Unmap(staging.get(), 0);
        }
    }
}
