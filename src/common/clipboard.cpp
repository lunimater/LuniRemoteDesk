#include "clipboard.h"

#include <objbase.h>
#include <wincodec.h>

#include <cstring>

#include "util.h"

namespace td {

namespace {
template <class T>
struct Com {
  T* p = nullptr;
  ~Com() { if (p) p->Release(); }
  T** operator&() { return &p; }
  T* operator->() { return p; }
  operator T*() { return p; }
};

IWICImagingFactory* Factory() {
  IWICImagingFactory* f = nullptr;
  CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
  return f;
}
}  // namespace

bool EncodePng(const uint8_t* bgra, int w, int h, std::vector<uint8_t>& png) {
  Com<IWICImagingFactory> f;
  f.p = Factory();
  if (!f.p) return false;
  Com<IStream> stream;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
  Com<IWICBitmapEncoder> enc;
  if (FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc))) return false;
  if (FAILED(enc->Initialize(stream, WICBitmapEncoderNoCache))) return false;
  Com<IWICBitmapFrameEncode> frame;
  if (FAILED(enc->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr))) return false;
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(frame->SetSize((UINT)w, (UINT)h)) || FAILED(frame->SetPixelFormat(&fmt))) return false;
  if (!IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA)) return false;
  if (FAILED(frame->WritePixels((UINT)h, (UINT)w * 4, (UINT)w * 4 * (UINT)h, (BYTE*)bgra))) return false;
  if (FAILED(frame->Commit()) || FAILED(enc->Commit())) return false;
  STATSTG st{};
  if (FAILED(stream->Stat(&st, STATFLAG_NONAME))) return false;
  HGLOBAL g = nullptr;
  if (FAILED(GetHGlobalFromStream(stream, &g))) return false;
  const size_t n = (size_t)st.cbSize.QuadPart;
  const void* p = GlobalLock(g);
  if (!p) return false;
  png.assign((const uint8_t*)p, (const uint8_t*)p + n);
  GlobalUnlock(g);
  return true;
}

bool DecodePng(const uint8_t* png, size_t len, std::vector<uint8_t>& bgra, int& w, int& h) {
  Com<IWICImagingFactory> f;
  f.p = Factory();
  if (!f.p) return false;
  HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, len);
  if (!g) return false;
  memcpy(GlobalLock(g), png, len);
  GlobalUnlock(g);
  Com<IStream> stream;
  if (FAILED(CreateStreamOnHGlobal(g, TRUE, &stream))) {
    GlobalFree(g);
    return false;
  }
  Com<IWICBitmapDecoder> dec;
  if (FAILED(f->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &dec))) return false;
  Com<IWICBitmapFrameDecode> frame;
  if (FAILED(dec->GetFrame(0, &frame))) return false;
  Com<IWICFormatConverter> conv;
  if (FAILED(f->CreateFormatConverter(&conv))) return false;
  if (FAILED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                              WICBitmapPaletteTypeCustom)))
    return false;
  UINT uw = 0, uh = 0;
  if (FAILED(conv->GetSize(&uw, &uh)) || uw == 0 || uh == 0 || uw > 16384 || uh > 16384) return false;
  bgra.resize((size_t)uw * uh * 4);
  if (FAILED(conv->CopyPixels(nullptr, uw * 4, (UINT)bgra.size(), bgra.data()))) return false;
  w = (int)uw;
  h = (int)uh;
  return true;
}

// CF_DIB memory -> top-down BGRA.
static bool DibToBgra(const uint8_t* dib, size_t size, std::vector<uint8_t>& out, int& w, int& h) {
  if (size < sizeof(BITMAPINFOHEADER)) return false;
  BITMAPINFOHEADER bi;
  memcpy(&bi, dib, sizeof(bi));
  if (bi.biSize < sizeof(BITMAPINFOHEADER) || bi.biPlanes != 1) return false;
  if (bi.biBitCount != 24 && bi.biBitCount != 32) return false;
  if (bi.biCompression != BI_RGB && bi.biCompression != BI_BITFIELDS) return false;
  w = bi.biWidth;
  h = bi.biHeight < 0 ? -bi.biHeight : bi.biHeight;
  if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return false;
  size_t off = bi.biSize + (size_t)bi.biClrUsed * 4;
  if (bi.biCompression == BI_BITFIELDS && bi.biSize == sizeof(BITMAPINFOHEADER)) off += 12;
  const int bpp = bi.biBitCount / 8;
  const size_t stride = ((size_t)w * bpp + 3) & ~(size_t)3;
  if (off + stride * h > size) return false;
  out.resize((size_t)w * h * 4);
  bool anyAlpha = false;
  for (int y = 0; y < h; ++y) {
    const uint8_t* src = dib + off + stride * (bi.biHeight < 0 ? y : h - 1 - y);
    uint8_t* dst = &out[(size_t)y * w * 4];
    for (int x = 0; x < w; ++x) {
      dst[x * 4 + 0] = src[x * bpp + 0];
      dst[x * 4 + 1] = src[x * bpp + 1];
      dst[x * 4 + 2] = src[x * bpp + 2];
      dst[x * 4 + 3] = bpp == 4 ? src[x * 4 + 3] : 255;
      anyAlpha |= dst[x * 4 + 3] != 0;
    }
  }
  if (!anyAlpha)  // 32-bit DIBs from most apps leave alpha at zero, meaning opaque
    for (size_t i = 3; i < out.size(); i += 4) out[i] = 255;
  return true;
}

void ClipboardSync::Start(OnChange cb) {
  Stop();
  cb_ = std::move(cb);
  run_ = true;
  th_ = std::thread([this] { Run(); });
}

void ClipboardSync::Stop() {
  if (!run_.exchange(false)) {
    if (th_.joinable()) th_.join();
    return;
  }
  if (DWORD t = tid_) PostThreadMessageW(t, WM_NULL, 0, 0);
  if (th_.joinable()) th_.join();
  std::lock_guard<std::mutex> lk(mu_);
  pending_.clear();
}

void ClipboardSync::SetRemote(uint8_t format, const uint8_t* data, size_t len) {
  if (!run_) return;
  {
    std::lock_guard<std::mutex> lk(mu_);
    pending_.clear();  // only the newest matters
    pending_.emplace_back(format, std::vector<uint8_t>(data, data + len));
  }
  if (DWORD t = tid_) PostThreadMessageW(t, WM_NULL, 0, 0);
}

static bool OpenClip(HWND w) {
  for (int i = 0; i < 10; ++i) {
    if (OpenClipboard(w)) return true;
    Sleep(15);  // another app is holding it
  }
  return false;
}

void ClipboardSync::ReadLocal() {
  if (!OpenClip(wnd_)) return;
  std::vector<uint8_t> data;
  uint8_t format = 0;
  const UINT pngFmt = RegisterClipboardFormatW(L"PNG");
  if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
      if (const wchar_t* w = (const wchar_t*)GlobalLock(h)) {
        const size_t maxChars = GlobalSize(h) / sizeof(wchar_t);
        size_t n = 0;
        while (n < maxChars && w[n]) ++n;
        std::string u = Narrow(std::wstring(w, n));
        GlobalUnlock(h);
        if (!u.empty() && u.size() <= kClipMaxText) {
          data.assign(u.begin(), u.end());
          format = kClipText;
        }
      }
    }
  } else if (IsClipboardFormatAvailable(pngFmt)) {
    if (HANDLE h = GetClipboardData(pngFmt)) {
      const size_t n = GlobalSize(h);
      if (const uint8_t* p = (const uint8_t*)GlobalLock(h)) {
        if (n > 8 && n <= kClipMaxImage) {
          data.assign(p, p + n);
          format = kClipPng;
        }
        GlobalUnlock(h);
      }
    }
  } else if (IsClipboardFormatAvailable(CF_DIB)) {
    if (HANDLE h = GetClipboardData(CF_DIB)) {
      const size_t n = GlobalSize(h);
      if (const uint8_t* p = (const uint8_t*)GlobalLock(h)) {
        std::vector<uint8_t> bgra;
        int w = 0, hh = 0;
        const bool ok = DibToBgra(p, n, bgra, w, hh);
        GlobalUnlock(h);
        if (ok && EncodePng(bgra.data(), w, hh, data) && data.size() <= kClipMaxImage) format = kClipPng;
      }
    }
  }
  CloseClipboard();
  if (format && cb_) cb_(format, data);
}

void ClipboardSync::Apply(uint8_t format, const std::vector<uint8_t>& data) {
  HGLOBAL text = nullptr, dib = nullptr, png = nullptr;
  if (format == kClipText) {
    std::wstring w = Widen(std::string(data.begin(), data.end()));
    text = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
    if (!text) return;
    memcpy(GlobalLock(text), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(text);
  } else if (format == kClipPng) {
    std::vector<uint8_t> bgra;
    int w = 0, h = 0;
    if (!DecodePng(data.data(), data.size(), bgra, w, h)) return;
    const size_t stride = (size_t)w * 4;
    dib = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + stride * h);
    if (!dib) return;
    uint8_t* p = (uint8_t*)GlobalLock(dib);
    BITMAPINFOHEADER bi{};
    bi.biSize = sizeof(bi);
    bi.biWidth = w;
    bi.biHeight = h;  // bottom-up, the form every app accepts
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;
    bi.biSizeImage = (DWORD)(stride * h);
    memcpy(p, &bi, sizeof(bi));
    for (int y = 0; y < h; ++y)
      memcpy(p + sizeof(bi) + stride * y, &bgra[stride * (size_t)(h - 1 - y)], stride);
    GlobalUnlock(dib);
    png = GlobalAlloc(GMEM_MOVEABLE, data.size());
    if (png) {
      memcpy(GlobalLock(png), data.data(), data.size());
      GlobalUnlock(png);
    }
  } else {
    return;
  }
  if (!OpenClip(wnd_)) {
    if (text) GlobalFree(text);
    if (dib) GlobalFree(dib);
    if (png) GlobalFree(png);
    return;
  }
  EmptyClipboard();
  // On success the clipboard owns the memory.
  if (text && !SetClipboardData(CF_UNICODETEXT, text)) GlobalFree(text);
  if (dib && !SetClipboardData(CF_DIB, dib)) GlobalFree(dib);
  if (png && !SetClipboardData(RegisterClipboardFormatW(L"PNG"), png)) GlobalFree(png);
  CloseClipboard();
  ownSeq_ = lastSeq_ = GetClipboardSequenceNumber();  // don't echo it back
}

void ClipboardSync::Run() {
  tid_ = GetCurrentThreadId();
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  MSG msg;
  PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // create the message queue
  // A window is required: with a null owner, SetClipboardData fails after EmptyClipboard.
  wnd_ = CreateWindowExW(0, L"STATIC", L"LuniRemoteDeskClipboard", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                         GetModuleHandleW(nullptr), nullptr);
  lastSeq_ = GetClipboardSequenceNumber();  // what is on the clipboard now is not sent
  while (run_) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 200, QS_ALLINPUT);
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    if (!run_) break;
    for (;;) {
      std::pair<uint8_t, std::vector<uint8_t>> item;
      {
        std::lock_guard<std::mutex> lk(mu_);
        if (pending_.empty()) break;
        item = std::move(pending_.front());
        pending_.pop_front();
      }
      Apply(item.first, item.second);
    }
    const DWORD seq = GetClipboardSequenceNumber();
    if (seq != lastSeq_) {
      lastSeq_ = seq;
      if (seq != ownSeq_) ReadLocal();
    }
  }
  if (wnd_) DestroyWindow(wnd_);
  wnd_ = nullptr;
  tid_ = 0;
  CoUninitialize();
}

}  // namespace td
