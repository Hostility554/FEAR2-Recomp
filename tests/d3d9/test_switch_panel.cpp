#include "../../shims/d3d9/switch_panel.h"
#include <cassert>
#include <fstream>
#include <vector>

// Run from the checkout with an optional 960x540 top-down BGRA live.bmp.
// Paint the same rectangles as the Switch build over the captured frame.
int main(int argc, char** argv) {
    using namespace switch_ui;
    Meter meter;
    for (unsigned i=0; i<=20; ++i) meter.sample(100+i*25,false);
    assert(meter.fps==40 && meter.tenths==250);
    meter.sample(900,true);
    for (unsigned i=0; i<=15; ++i) meter.sample(19000+i*34,false);
    assert(meter.fps==29 && meter.tenths==340);
    meter.sample(19600,true);
    for (unsigned i=0; i<=15; ++i) meter.sample(20000+i*34,false,true);
    assert(meter.fps==29 && meter.output==59);
    std::vector<uint8_t> bmp(54+960*540*4);
    if (argc>1) {
        std::ifstream in(argv[1],std::ios::binary);
        assert(in.read(reinterpret_cast<char*>(bmp.data()),bmp.size()));
        assert(bmp[0]=='B' && bmp[1]=='M' && bmp[10]==54 && bmp[28]==32);
    }
    int draws=0;
    auto draw=[&](int x,int y,int w,int h,uint32_t color) {
        assert(x>=0 && y>=0 && x+w<=484 && y+h<=454 && w>0 && h>0);
        ++draws;
        const auto alpha=color>>24;
        for (int j=0;j<h;++j) for(int i=0;i<w;++i) {
            auto p=bmp.data()+54+4*(960*(j+y)+x+i);
            for(int k=0;k<3;++k)
                p[k]=uint8_t((p[k]*(255-alpha)+((color>>(8*k))&255)*alpha+127)/255);
            p[3]=255;
        }
    };
    paint(draw,meter,None); assert(!draws);
    controllerEnabled=false; paint(draw,meter,None); assert(draws>1);
    controllerEnabled=true; draws=0;
    for (auto mode:{InputTape::Playing,InputTape::Recording}) {
        tape.mode=mode; tape.seconds=299; paint(draw,meter,None); assert(draws>1); draws=0;
    }
    tape.mode=InputTape::Idle;
    // FPS number plus the clocks/mode/temperature/battery line. All rects go
    // into one batched overlay draw, rebuilt only when the text changes.
    counter=true; paint(draw,meter,None); assert(draws>0 && draws<600);
    switch_ui::open=true;
    selected=Generation; generation=true;
    aim=60;
    paint(draw,meter,None);
    if (argc>2) {
        std::ofstream out(argv[2],std::ios::binary);
        assert(out.write(reinterpret_cast<char*>(bmp.data()),bmp.size()));
    }
    for (int i=0;i<RowCount;++i) {
        selected=i; aim=100; look=200; tracking=false; counter=false;
        paint(draw,meter,None);
    }
    switch_ui::open=false;
    for(int i=Saved;i<=GenerationFailed;++i) paint(draw,meter,i);
    std::puts("PASS: frame meter, capture exclusion and panel bounds");
}
