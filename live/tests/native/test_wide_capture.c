#include "convert.h"
#include "live_jpeg_source.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_wide(unsigned format, unsigned stride)
{
    const unsigned width = 400, rows = 240;
    const unsigned pixelBytes = format == FB_RGBA8 ? 4 : format == FB_BGR8 ? 3 : 2;
    const unsigned columnBytes = rows * pixelBytes;
    size_t packedSize = (size_t)width * columnBytes;
    size_t wideSize = (size_t)width * 2 * stride;
    unsigned char *packed = malloc(packedSize), *wide = malloc(wideSize);
    LiveJpegSource *source = live_jpeg_source_create(width);
    assert(packed && wide && source);
    memset(wide, 0x6b, wideSize);
    for (unsigned x = 0; x < width; ++x) {
        unsigned char *column = packed + x * columnBytes;
        for (unsigned i = 0; i < columnBytes; ++i) column[i] = (unsigned char)(i + 13 * x);
        memcpy(wide + x * 2 * stride, column, columnBytes);
    }
    assert(live_jpeg_source_update(source, packed, packedSize, format, columnBytes) == 375);
    assert(live_jpeg_source_update(source, wide, wideSize, format, 2 * stride) == 0);
    wide[stride + 1] ^= 0xff;                 /* unselected column */
    assert(live_jpeg_source_update(source, wide, wideSize, format, 2 * stride) == 0);
    wide[2 * stride + 1] ^= 0xff;             /* selected column, including RGBA colour */
    assert(live_jpeg_source_update(source, wide, wideSize, format, 2 * stride) == 1);
    assert(live_jpeg_source_update(source, wide, (width-1) * 2 * stride + columnBytes - 1,
                                   format, 2 * stride) == -1);
    live_jpeg_source_destroy(source);
    free(wide);
    free(packed);
}

/* Compare the aligned three-word BGR path and its unaligned fallback to
 * direct byte extraction. Include stride padding and the last sampled row. */
static void check_bgr_half(unsigned cols, unsigned stride, unsigned skew)
{
    const unsigned rows = 240;
    unsigned char *storage = malloc(skew + (cols - 2) * stride + rows * 3);
    uint16_t *dest = malloc((cols / 2 * 120 + 1) * sizeof(*dest));
    assert(storage && dest);
    unsigned char *src = storage + skew;
    for (unsigned i = 0; i < (cols - 2) * stride + rows * 3; ++i)
        src[i] = (unsigned char)(i * 149 + (i >> 4));
    dest[cols / 2 * 120] = 0x51ad;
    assert(fb_to_rgb565(dest, src, FB_BGR8, cols, rows, stride, 2) == cols * 120);
    for (unsigned x = 0; x < cols; x += 2)
        for (unsigned y = 0; y < rows; y += 2) {
            const unsigned char *p = src + x * stride + 3 * y;
            unsigned ref = ((p[2] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[0] >> 3);
            assert(dest[(x / 2) * 120 + y / 2] == ref);
        }
    assert(dest[cols / 2 * 120] == 0x51ad);
    free(dest);
    free(storage);
}

static void check_gray(unsigned format, unsigned pitch, unsigned skew, int native)
{
    const unsigned bytes = format == FB_RGBA8 ? 4 : format == FB_BGR8 ? 3 : 2;
    const unsigned step = native ? 1 : 2, cols = 22;
    const unsigned size = (cols-step)*pitch + 240*bytes, output_size = cols / step * 120;
    unsigned char *storage = malloc(skew + size);
    unsigned char out[22*120+1];
    assert(storage);
    unsigned char *src = storage + skew;
    for(unsigned i=0;i<size;++i) src[i]=(unsigned char)(i*167u + (i/241u)*31u);
    out[output_size]=0x9e;
    unsigned count = native ? fb_to_gray4_native(out,src,format | 0x60,cols,pitch)
                            : fb_to_gray4(out,src,format | 0x60,cols,pitch);
    assert(count == output_size);
    for(unsigned x=0;x<cols;x+=step) for(unsigned y=0;y<240;y+=step) {
        const unsigned char *p=src+x*pitch+y*bytes;
        unsigned r,g,b;
        if (format==FB_RGBA8 || format==FB_BGR8) {
            p += format==FB_RGBA8;
            b=p[0]>>4; g=p[1]>>4; r=p[2]>>4;
        } else {
            unsigned v=p[0]+p[1]*256u;
            unsigned gshift=format==FB_RGB565 ? 5 : format==FB_RGB5A1 ? 6 : 4;
            unsigned gbits=format==FB_RGB565 ? 6 : format==FB_RGB5A1 ? 5 : 4;
            unsigned bshift=format==FB_RGB565 ? 0 : format==FB_RGB5A1 ? 1 : 4;
            r=v>>12;
            g=format==FB_RGBA4 ? ((v>>8)&15u) : (((v>>gshift)&((1u<<gbits)-1u))>>(gbits-4));
            b=format==FB_RGBA4 ? ((v>>4)&15u) : (((v>>bshift)&31u)>>1);
        }
        unsigned actual = out[(x/step)*120+y/2];
        if (native) actual = (actual >> (4*(y%2))) & 15;
        assert(actual==(2*r+5*g+b+4)/8);
    }
    assert(out[output_size]==0x9e);
    free(storage);
}

int main(void)
{
    check_bgr_half(400, 720, 0);
    check_bgr_half(320, 721, 0);
    check_bgr_half(22, 1440, 1);
    check_bgr_half(4, 724, 2);
    for (unsigned fmt = FB_RGBA8; fmt <= FB_RGBA4; ++fmt) {
        for (int native = 0; native <= 1; ++native) {
            check_gray(fmt,960,0,native);
            check_gray(fmt,1920,1,native);
            check_gray(fmt,961,2,native);
        }
        check_wide(fmt, 960);
        check_wide(fmt, 1920);
    }
    puts("Wide LCD source matches the even-column reference");
    return 0;
}
