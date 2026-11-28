#include "live_codec.h"
#include "live_gray.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static LiveScratch scratch;
static uint16_t pixels[400*240];
static uint8_t data[40000],rgb[400*240*3];
static void test_sampled_top(void) {
    static uint16_t top[200*120];
    for (unsigned x=0;x<200;x++)
        for (unsigned y=0;y<120;y++)
            top[x*120+119-y] = ((x*3+y*5+x/7) % 11 < 5) ? 0x001f : 0xf800;
    /* One full output tile in the fourth tile row must take the solid path.
       Equal endpoints select mask zero in the canonical LTC1 bitstream. */
    for (unsigned x=8;x<12;x++)
        for (unsigned y=12;y<16;y++)
            top[x*120+119-y] = 0xf800;
    assert(!live_encode_top_tiles(top,data,LIVE_TOP_TILE_BYTES-1));
    assert(live_encode_top_tiles(top,data,LIVE_TOP_TILE_BYTES)==LIVE_TOP_TILE_BYTES);
    const uint8_t solid_red[7] = {0, 0, 0xf8, 0, 0xf8, 0, 0};
    assert(!memcmp(data+12+(3*50+2)*7,solid_red,sizeof solid_red));
    assert(live_decode(data,LIVE_TOP_TILE_BYTES,rgb,sizeof rgb)==(int)sizeof rgb);
    for (unsigned y=0;y<240;y++)
        for (unsigned x=0;x<400;x++) {
            const uint8_t *p = rgb + 3*(y*400+x);
            int red = top[(x/2)*120+119-y/2] == 0xf800;
            assert(p[0]==(red?255:0) && !p[1] && p[2]==(red?0:255));
        }
}
static void test_gray_top(void) {
    uint8_t storage[200*120+1], *samples = storage + 1;
    for (unsigned i=0; i<200*120; ++i)
        samples[i]=(uint8_t)((i*7u + i/37u + i*i/479u) & 15u);
    for (unsigned x=72; x<76; ++x) memset(samples+x*120+96, 13, 4);
    data[LIVE_GRAY_TOP_BYTES]=0x93;
    assert(!live_encode_gray_top(samples,data,LIVE_GRAY_TOP_BYTES-1));
    assert(live_encode_gray_top(samples,data,LIVE_GRAY_TOP_BYTES)==LIVE_GRAY_TOP_BYTES);
    assert(data[LIVE_GRAY_TOP_BYTES]==0x93);
    assert(!memcmp(data,"LTG1",4));
    assert(live_decode_gray_top(data,LIVE_GRAY_TOP_BYTES,rgb,sizeof rgb)==(int)sizeof rgb);
    for (unsigned x=0;x<200;x+=4) for (unsigned r=0;r<120;r+=4) {
        unsigned lo=15,hi=0,mask=0;
        for (unsigned j=0;j<4;++j) for(unsigned i=0;i<4;++i) {
            unsigned v=samples[(x+i)*120+r+j];
            if(v<lo) lo=v;
            if(v>hi) hi=v;
        }
        const uint8_t *tile=data+4+3*((x/4)*30+r/4);
        assert(tile[0]==(hi*16+lo));
        for (unsigned j=0;j<4;++j) for(unsigned i=0;i<4;++i) {
            unsigned one=samples[(x+i)*120+r+j]>(lo+hi)/2;
            mask |= one << (j*4+i);
            unsigned y=2*(119-r-j), v=(one?hi:lo)*17;
            for (unsigned dy=0;dy<2;++dy) for (unsigned dx=0;dx<2;++dx) {
                const uint8_t *p=rgb+3*(400*(y+dy)+2*(x+i)+dx);
                assert(p[0]==v && p[1]==v && p[2]==v);
            }
        }
        assert(tile[1]+(tile[2]<<8)==(int)mask);
    }
    assert(live_decode_gray_top(data,LIVE_GRAY_TOP_BYTES-1,rgb,sizeof rgb)<0);
    assert(live_decode_gray_top(data,LIVE_GRAY_TOP_BYTES+1,rgb,sizeof rgb)<0);
    assert(live_decode_gray_top(data,LIVE_GRAY_TOP_BYTES,rgb,sizeof rgb-1)<0);
    data[0]=0;
    assert(live_decode_gray_top(data,LIVE_GRAY_TOP_BYTES,rgb,sizeof rgb)<0);
}
/* Every native input pixel is distinguishable from its horizontal and
 * vertical neighbours. An accidental half-resolution path fails this test. */
static void test_gray_native(void) {
    static uint8_t packed[LIVE_GRAY_NATIVE_SAMPLES_BYTES];
    for (unsigned x=0; x<400; ++x)
        for (unsigned r=0; r<240; r+=2) {
            unsigned v = ((x + r/2) & 1u) ? 0xc2u : 0x2cu;
            packed[x*120 + r/2] = (uint8_t)v;
        }
    assert(!live_encode_gray_native(packed,data,LIVE_GRAY_NATIVE_BYTES-1));
    data[LIVE_GRAY_NATIVE_BYTES] = 0x9c;
    assert(live_encode_gray_native(packed,data,sizeof data)==LIVE_GRAY_NATIVE_BYTES);
    assert(!memcmp(data,"LTG2",4) && data[LIVE_GRAY_NATIVE_BYTES] == 0x9c);
    assert(live_decode_gray_top(data,LIVE_GRAY_NATIVE_BYTES,rgb,sizeof rgb)==(int)sizeof rgb);
    for (unsigned x=0; x<400; ++x)
        for (unsigned y=0; y<240; ++y) {
            unsigned row = 239-y;
            unsigned v = (packed[x*120 + row/2] >> (4*(row%2))) & 15u;
            const uint8_t *p = rgb + (y*400+x)*3;
            assert(p[0]==17*v && p[1]==17*v && p[2]==17*v);
        }
    assert(live_decode_gray_top(data,LIVE_GRAY_NATIVE_BYTES-1,rgb,sizeof rgb)<0);
    assert(live_decode_gray_top(data,LIVE_GRAY_TOP_BYTES,rgb,sizeof rgb)<0);
    data[3] = '1';
    assert(live_decode_gray_top(data,LIVE_GRAY_NATIVE_BYTES,rgb,sizeof rgb)<0);
}

int main(void) {
    test_gray_native();
    test_gray_top();
    test_sampled_top();
    for(unsigned w=320;w<=400;w+=80) {
        for(unsigned i=0;i<w*240;i++)pixels[i]=(uint16_t)(i*1777u);
        size_t minimum=12+w*240/64*7;
        assert(!live_encode(&scratch,pixels,w,240,minimum-1,data,sizeof data));
        for(size_t budget=minimum;budget<=25000;budget+=137) {
            size_t n=live_encode(&scratch,pixels,w,240,budget,data,sizeof data);
            assert(n>=minimum&&n<=budget);
            assert(live_decode(data,n,rgb,sizeof rgb)==(int)(w*240*3));
            assert(live_decode(data,n-1,rgb,sizeof rgb)==-1);
        }
    }
    /* Known red top-left corner tests the 3DS rotated-memory transform. */
    memset(pixels,0,sizeof pixels);
    for(unsigned x=0;x<8;x++)for(unsigned y=232;y<240;y++)pixels[x*240+y]=0xf800;
    size_t n=live_encode(&scratch,pixels,400,240,22000,data,sizeof data);
    assert(live_decode(data,n,rgb,sizeof rgb)>0);
    assert(rgb[0]==255&&rgb[1]==0&&rgb[2]==0);
    assert(rgb[(239*400)*3]==0);
    data[12]=99;assert(live_decode(data,n,rgb,sizeof rgb)==-1);
    for(unsigned i=0;i<20000;i++) {
        size_t len=(i*13)%sizeof data;
        for(size_t j=0;j<len;j++)data[j]=(uint8_t)rand();
        assert(live_decode(data,len,rgb,sizeof rgb)==-1);
    }
    puts("live codec: budget, dimensions, truncation, rotation, malformed input OK");
    return 0;
}
