#include "core/runtime.h"
#include "menu/ui.h"

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>

namespace {
template <class Open>
bool read_rgb(Open open, int& w, int& h, std::vector<uint8_t>& rgb) {
    const HRESULT began = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* factory = nullptr;
    IStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* source = nullptr;
    UINT x = 0, y = 0;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) && SUCCEEDED(open(factory, stream, decoder)) &&
              SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat24bppRGB, frame, &source)) &&
              SUCCEEDED(source->GetSize(&x, &y)) && x && y && x <= 4096 && y <= 4096;
    if (ok) {
        w = (int)x;
        h = (int)y;
        rgb.resize((size_t)x * y * 3);
        ok = SUCCEEDED(source->CopyPixels(nullptr, x * 3, (UINT)rgb.size(), rgb.data()));
    }
    for (IUnknown* p : std::initializer_list<IUnknown*>{source, frame, decoder, stream, factory})
        if (p) p->Release();
    if (SUCCEEDED(began)) CoUninitialize();
    return ok;
}
}

bool picture_read(const fs::path& file, LoadingImage& out) {
    return read_rgb([&](IWICImagingFactory* f, IStream*&, IWICBitmapDecoder*& d) { return f->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d); }, out.w, out.h, out.rgb);
}
#else
#include "os/os.h"

#include <SDL3/SDL_surface.h>
#include <csetjmp>
#include <cstdio>
#include <jpeglib.h>

namespace {
struct Failed {
    jpeg_error_mgr base;
    jmp_buf back;
};

bool read_jpeg(FILE* f, LoadingImage& out) {
    jpeg_decompress_struct d{};
    Failed failed;
    d.err = jpeg_std_error(&failed.base);
    failed.base.error_exit = [](j_common_ptr c) { longjmp(((Failed*)c->err)->back, 1); };
    failed.base.output_message = [](j_common_ptr) {};
    if (setjmp(failed.back)) {
        jpeg_destroy_decompress(&d);
        return false;
    }
    jpeg_create_decompress(&d);
    jpeg_stdio_src(&d, f);
    jpeg_read_header(&d, TRUE);
    d.out_color_space = JCS_RGB;
    jpeg_start_decompress(&d);
    if (d.output_width > 4096 || d.output_height > 4096) longjmp(failed.back, 1);
    out.w = (int)d.output_width;
    out.h = (int)d.output_height;
    out.rgb.resize((size_t)out.w * out.h * 3);
    while (d.output_scanline < d.output_height) {
        JSAMPROW row = out.rgb.data() + (size_t)d.output_scanline * out.w * 3;
        jpeg_read_scanlines(&d, &row, 1);
    }
    jpeg_finish_decompress(&d);
    jpeg_destroy_decompress(&d);
    return true;
}
}

bool picture_read(const fs::path& file, LoadingImage& out) {
    FILE* f = os::open_file(file, "rb");
    if (!f) return false;
    const int first = fgetc(f), second = fgetc(f);
    rewind(f);
    const bool jpeg = first == 0xFF && second == 0xD8, read = jpeg && read_jpeg(f, out);
    fclose(f);
    if (jpeg) return read;
    SDL_Surface* loaded = SDL_LoadSurface(file.c_str());
    SDL_Surface* rgb = loaded ? SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGB24) : nullptr;
    SDL_DestroySurface(loaded);
    const bool ok = rgb && rgb->w > 0 && rgb->h > 0 && rgb->w <= 4096 && rgb->h <= 4096;
    if (ok) {
        out.w = rgb->w;
        out.h = rgb->h;
        out.rgb.resize((size_t)out.w * out.h * 3);
        for (int y = 0; y < out.h; y++) memcpy(out.rgb.data() + (size_t)y * out.w * 3, (const uint8_t*)rgb->pixels + (size_t)y * rgb->pitch, (size_t)out.w * 3);
    }
    SDL_DestroySurface(rgb);
    return ok;
}
#endif
