#pragma once
#include "../input/switch_settings.h"

namespace switch_ui {
// Top to bottom, one five-bit row per byte. Pixel-aligned at 960x540.
// The panel needs no external assets, font service or GPU texture uploads.
inline const uint8_t* glyph(char ch) {
    static constexpr uint8_t letters[][7]={
        {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{15,16,16,16,16,16,15},
        {30,17,17,17,17,17,30},{31,16,16,30,16,16,31},{31,16,16,30,16,16,16},
        {15,16,16,19,17,17,15},{17,17,17,31,17,17,17},{14,4,4,4,4,4,14},
        {7,2,2,2,2,18,12},{17,18,20,24,20,18,17},{16,16,16,16,16,16,31},
        {17,27,21,21,17,17,17},{17,25,25,21,19,19,17},{14,17,17,17,17,17,14},
        {30,17,17,30,16,16,16},{14,17,17,17,21,18,13},{30,17,17,30,20,18,17},
        {15,16,16,14,1,1,30},{31,4,4,4,4,4,4},{17,17,17,17,17,17,14},
        {17,17,17,17,17,10,4},{17,17,17,21,21,27,17},{17,17,10,4,10,17,17},
        {17,17,10,4,4,4,4},{31,1,2,4,8,16,31},
        {14,17,17,17,17,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},
        {30,1,1,14,1,1,30},{2,6,10,18,31,2,2},{31,16,16,30,1,1,30},
        {14,16,16,30,17,17,14},{31,1,2,4,8,8,8},{14,17,17,14,17,17,14},
        {14,17,17,15,1,1,14},{17,17,2,4,8,17,17},{0,0,0,0,0,6,6},
        {0,0,0,31,0,0,0},{0,4,4,31,4,4,0},{2,4,8,16,8,4,2},
        {8,4,2,1,2,4,8},{0,1,2,4,8,16,0},{}
    };
    if (ch>='A' && ch<='Z') return letters[ch-'A'];
    if (ch>='0' && ch<='9') return letters[26+ch-'0'];
    const char* symbols="%.-+<>/";
    for (int i=0;symbols[i];++i) if (ch==symbols[i]) return letters[36+i];
    return letters[43];
}

struct Meter {
    uint64_t start=0;
    unsigned intervals=0, fps=0, tenths=0, extras=0, output=0;
    void sample(uint64_t ms, bool capture, bool generated=false) {
        if (capture || !start || ms<start || ms-start>2000) {
            start=capture ? 0 : ms;
            intervals=extras=0;
            return;
        }
        ++intervals;
        extras+=generated;
        const auto dt=ms-start;
        if (dt<500) return;
        fps=unsigned((1000ull*intervals+dt/2)/dt);
        output=unsigned((1000ull*(intervals+extras)+dt/2)/dt);
        tenths=unsigned((dt*10+intervals/2)/intervals);
        intervals=extras=0; start=ms;
    }
};

template<class Rect>
inline void paint(Rect rect, const Meter& meter, int message) {
    constexpr uint32_t white=0xfff2f8ff, cyan=0xff55e2ff, muted=0xffb4c9dd, green=0xff83ff86;
    auto text=[&](int x,int y,const char* label,uint32_t color,int size=2) {
        for (;*label;++label,x+=6*size) {
            const auto* rows=glyph(*label);
            for (int row=0;row<7;++row) {
                for (int col=0;col<5;) {
                    if (!(rows[row] & (16>>col))) { ++col; continue; }
                    const int first=col++;
                    while (col<5 && (rows[row] & (16>>col))) ++col;
                    rect(x+first*size,y+row*size,(col-first)*size,size,color);
                }
            }
        }
    };
    char buf[64];
    if (counter) {
        std::snprintf(buf,sizeof(buf),"%u",meter.fps);
        rect(22,14,meter.fps>=100 ? 104 : 86,30,0xce07121e);
        text(29,18,buf,green,3);
        text(meter.fps>=100 ? 90 : 72,25,"FPS",white,1);
    }
    if (counter) {
        // Second line: clocks, power mode, temperature and battery, refreshed
        // with each perf window (about every 2 s).
        unsigned cpu=0,gpu=0;
        int temp=-1,battery=-1,docked=-1;
        readStats(cpu,gpu,temp,battery,docked);
        int n=std::snprintf(buf,sizeof(buf),"CPU %u  GPU %u",cpu,gpu);
        if (docked>=0) n+=std::snprintf(buf+n,sizeof(buf)-n,"  %s",docked ? "DOCKED" : "HANDHELD");
        if (temp>=0) n+=std::snprintf(buf+n,sizeof(buf)-n,"  %d.%dC",temp/10,temp%10);
        if (battery>=0) std::snprintf(buf+n,sizeof(buf)-n,"  BAT %d%%",battery);
        const int width=12+int(std::char_traits<char>::length(buf))*6;
        rect(22,47,width,15,0xce07121e);
        text(28,51,buf,muted,1);
    }
    if (!open && autoStage.load()) {
        // Progress badge while AUTO TEST runs (top centre).
        std::snprintf(buf,sizeof(buf),"AUTO TEST %d/%d",autoDone.load(),autoTotal);
        rect(254,14,216,30,0xce07121e);
        text(264,22,buf,0xffffd166);
    }
    if (!open) {
        int mode=tape.mode.load();
        if (mode!=InputTape::Idle || !controllerEnabled) {
            if (mode==InputTape::Idle) std::snprintf(buf,sizeof buf,"PAD OFF");
            else std::snprintf(buf,sizeof buf,"%s %u S",mode==InputTape::Playing ? "PLAY" : mode==InputTape::Manual ? "MANUAL" : "REC",tape.seconds.load());
            rect(254,14,168,30,0xce07121e);
            text(264,22,buf,mode==InputTape::Recording ? 0xffff9970 : cyan);
        }
        const char* msg=message==Saved ? "SETTINGS SAVED" : message==SaveFailed ? "SAVE FAILED - SESSION ONLY" :
                        message==Busy ? "GPU BUSY" : message==Captured ? "GPU DUMP SAVED" :
                        message==CaptureFailed ? "GPU DUMP FAILED" :
                                                message==Marked ? "ISSUE MARKED IN LOG" :
                        message==ClockFailed ? "GPU CLOCK REJECTED" :
                        message==AutoDone ? "AUTO TEST DONE - SEND LOGS" : nullptr;
        if (msg) {
            rect(22,52,348,34,0xee091623);
            text(34,62,msg,message==Saved || message==Captured || message==Marked || message==AutoDone ? green : 0xffffaa70);
        }
        return;
    }
    const int focus=selected.load();
    rect(26,56,458,398,0x74000000);
    rect(22,52,458,398,0xff416485);
    rect(23,53,456,396,0xf5091420);
    rect(23,53,456,37,0xff1169aa);
    rect(23,89,456,2,cyan);
    for (int i=0;i<3;++i) {
        rect(37,64+i*7,21,2,white);
        rect(40+(i==1 ? 10 : i*2),62+i*7,5,6,cyan);
    }
    text(70,64,"QUICK SETTINGS",white);
    std::snprintf(buf,sizeof(buf),"%u FPS  %u.%u MS",meter.fps,meter.tenths/10,meter.tenths%10);
    text(465-int(std::char_traits<char>::length(buf))*12,64,buf,white);

    constexpr const char* labels[]={"AIM ASSIST","LOOK SPEED","FPS COUNTER","CONTROLLER","MOTION BLUR","AUTO TEST","MARK ISSUE","GPU DUMP"};
    // Keep the focused row on screen; scroll only when it leaves the window.
    static int top=0;
    if (focus<top) top=focus;
    if (focus>=top+VisibleRows) top=focus-VisibleRows+1;
    top=std::clamp(top,0,std::max(0,int(RowCount)-VisibleRows));
    if (RowCount>VisibleRows) {
        constexpr int track=VisibleRows*24-2;
        const int thumb=std::max(12,track*VisibleRows/int(RowCount));
        rect(473,95,4,track,0xff142638);
        rect(473,95+(track-thumb)*top/(int(RowCount)-VisibleRows),4,thumb,cyan);
    }
    for (int row=top;row<RowCount && row<top+VisibleRows;++row) {
        int y=95+(row-top)*24;
        const bool active=focus==row;
        rect(31,y,440,22,active ? 0xff164d79 : 0xff142638);
        if (active) rect(31,y,4,22,cyan);
        text(46,y+5,labels[row],active ? white : muted);
        if (row==Assist) {
            const int level=std::clamp(assistLevel.load(),0,2);
            text(352,y+5,assistNames[level],active ? white : cyan);
            if (active) { text(331,y+5,"<",cyan); text(446,y+5,">",cyan); }
        } else if (row==Look) {
            // 10-200%, 100% (the former 75%) in the middle of the bar.
            int v=look.load();
            int filled=std::clamp(v/2,0,100);
            rect(239,y+10,100,5,0xff071727);
            if (filled) rect(239,y+10,filled,5,cyan);
            rect(237+filled,y+6,5,13,white);
            std::snprintf(buf,sizeof(buf),"%d%%",v);
            text(431-int(std::char_traits<char>::length(buf))*12,y+5,buf,white);
            if (active) { text(355,y+5,"<",cyan); text(446,y+5,">",cyan); }
        } else if (row==AutoTest) {
            if (autoStage.load()) std::snprintf(buf,sizeof(buf),"STOP %d/%d",autoDone.load(),autoTotal);
            else std::snprintf(buf,sizeof(buf),"START >");
            text(352,y+5,buf,active ? white : cyan);
        } else if (row==Mark) {
            std::snprintf(buf,sizeof(buf),"MARK %u >",marks.load()+1);
            text(352,y+5,buf,active ? white : cyan);
        } else if (row==Dump) {
            text(352,y+5,"CAPTURE >",active ? white : cyan);
        } else {
            const bool on=row==MotionBlur ? visual::motion_blur.load() : row==Controller ? controllerEnabled.load() : row==Counter ? counter.load() : tracking.load();
            text(370,y+5,on ? "ON" : "OFF",on ? cyan : muted);
            rect(420,y+3,36,18,on ? 0xff058bb1 : 0xff526577);
            rect(on ? 440 : 422,y+5,14,14,white);
        }
    }
    const char* hints[]={assistLevel.load()==AssistLow ? "LOW: LIGHT BULLET ASSIST ONLY" :
                         assistLevel.load()==AssistHigh ? "HIGH: STRONG SNAP, TRACK AND ASSIST" : "STANDARD: CONSOLE-STYLE ASSIST",
                         "RIGHT STICK - 100% IS THE DEFAULT",
                         "BASE IS GAME FPS / OUT IS SUBMITTED","LIVE PAD / OVERLAY ALWAYS ACTIVE","OFF IS STOPGAP / ON SHOWS RAW BLUR","A STARTS - PLAY UNTIL IT SAYS DONE","A ADDS A NUMBERED LOG MARKER","ONE FRAME - ALLOW ABOUT 20 SEC"};
    static_assert(std::size(labels)==RowCount && std::size(hints)==RowCount);
    const char* status[]={"","INPUT SAVED","SAVE FAILED","NO VALID ROUTE","REPLAY DONE","STOPPED"};
    const int result=tape.result.load();
    text(37,392,hints[focus],cyan);
    if (result) text(37,425,status[result],cyan);
    else text(37,425,"<> ADJUST",muted);
    rect(32,414,438,1,0xff39516b);
    text(192,425,focus==AutoTest ? (autoStage.load() ? "A STOP" : "A START") : focus==Mark ? "A MARK" : focus==Dump ? "A CAPTURE" : "A CHANGE",white);
    text(360,425,"B CLOSE",white);
}
} // namespace switch_ui
