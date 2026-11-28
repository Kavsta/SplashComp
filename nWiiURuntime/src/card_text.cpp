// pm-mfx2: CoreText rasteriser for the compile/loading card (see runtime/card_text.h).
// Compiled as Objective-C++ on Apple (CMake adds -x objective-c++ -fobjc-arc).
#include "runtime/card_text.h"

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace nwii::runtime::cardtext {
namespace {

// Font of the given pixel height (ascent + descent), cached per size.
CTFontRef font_for(float pixel_height) {
    static float cached_px = 0.0f;
    static CTFontRef cached = nullptr;
    if (cached != nullptr && cached_px == pixel_height) {
        return cached;
    }
    if (cached != nullptr) {
        CFRelease(cached);
        cached = nullptr;
    }
    CTFontRef probe = CTFontCreateWithName(CFSTR("HelveticaNeue-Medium"), 100.0, nullptr);
    if (probe == nullptr) {
        probe = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, 100.0, nullptr);
    }
    if (probe == nullptr) {
        return nullptr;
    }
    const double line = CTFontGetAscent(probe) + CTFontGetDescent(probe);
    const double size = line > 0 ? 100.0 * pixel_height / line : pixel_height;
    cached = CTFontCreateCopyWithAttributes(probe, size, nullptr, nullptr);
    CFRelease(probe);
    cached_px = pixel_height;
    return cached;
}

CTLineRef make_line(const char* text, CTFontRef font) {
    CFStringRef str = CFStringCreateWithCString(nullptr, text, kCFStringEncodingUTF8);
    if (str == nullptr) {
        return nullptr;
    }
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    const CGFloat white[4] = {1, 1, 1, 1};
    CGColorRef color = CGColorCreate(cs, white);
    const void* keys[] = {kCTFontAttributeName, kCTForegroundColorAttributeName};
    const void* vals[] = {font, color};
    CFDictionaryRef attrs = CFDictionaryCreate(nullptr, keys, vals, 2,
                                               &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef as = CFAttributedStringCreate(nullptr, str, attrs);
    CTLineRef line = as != nullptr ? CTLineCreateWithAttributedString(as) : nullptr;
    if (as != nullptr) CFRelease(as);
    CFRelease(attrs);
    CGColorRelease(color);
    CGColorSpaceRelease(cs);
    CFRelease(str);
    return line;
}

}  // namespace

float measure(const char* text, float pixel_height) {
    if (text == nullptr || text[0] == '\0' || !(pixel_height >= 1.0f) || pixel_height > 512.0f) {
        return 0.0f;
    }
    CTFontRef font = font_for(pixel_height);
    if (font == nullptr) {
        return 0.0f;
    }
    CTLineRef line = make_line(text, font);
    if (line == nullptr) {
        return 0.0f;
    }
    const double w = CTLineGetTypographicBounds(line, nullptr, nullptr, nullptr);
    CFRelease(line);
    return static_cast<float>(std::ceil(w));
}

bool rasterize(const char* text, float pixel_height, std::vector<uint8_t>& rgba, int& w,
               int& h) {
    if (text == nullptr || text[0] == '\0' || !(pixel_height >= 1.0f) || pixel_height > 512.0f) {
        return false;
    }
    CTFontRef font = font_for(pixel_height);
    if (font == nullptr) {
        return false;
    }
    CTLineRef line = make_line(text, font);
    if (line == nullptr) {
        return false;
    }
    CGFloat ascent = 0, descent = 0, leading = 0;
    const double tw = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
    w = std::max(1, static_cast<int>(std::ceil(tw)) + 2);
    h = std::max(1, static_cast<int>(std::ceil(ascent + descent)));
    rgba.assign(static_cast<size_t>(w) * h * 4, 0);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(rgba.data(), w, h, 8, static_cast<size_t>(w) * 4, cs,
                                             static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) |
                                                 static_cast<uint32_t>(kCGBitmapByteOrder32Big));
    CGColorSpaceRelease(cs);
    if (ctx == nullptr) {
        CFRelease(line);
        return false;
    }
    CGContextSetShouldAntialias(ctx, true);
    CGContextSetShouldSmoothFonts(ctx, false);  // grey AA, no subpixel colour fringes
    CGContextSetTextPosition(ctx, 1.0, descent);
    CTLineDraw(line, ctx);
    CGContextFlush(ctx);
    CGContextRelease(ctx);
    CFRelease(line);
    // white premultiplied: colour == alpha; store straight alpha with white RGB
    for (size_t i = 0; i < rgba.size(); i += 4) {
        const uint8_t a = rgba[i + 3];
        rgba[i] = rgba[i + 1] = rgba[i + 2] = 255;
        rgba[i + 3] = a;
    }
    return true;
}

}  // namespace nwii::runtime::cardtext

#else  // not Apple: no rasteriser, the card keeps the debug font

namespace nwii::runtime::cardtext {
bool rasterize(const char*, float, std::vector<uint8_t>&, int&, int&) { return false; }
float measure(const char*, float) { return 0.0f; }
}  // namespace nwii::runtime::cardtext

#endif
