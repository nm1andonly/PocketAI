#pragma once
#include <M5Unified.h>
#include <math.h>
#include "Text.h"
#include "Setup.h"
#include "Realtime.h"

namespace pocket {
M5Canvas canvas(&M5.Display);
uint16_t* previous = nullptr;
bool firstFrame = true;
constexpr uint16_t white=0xffff, black=0, panel=0x18e3, lineColor=0x3186, muted=0xb596;
uint16_t gray(int value) {
  return ((value >> 3) << 11) | ((value >> 2) << 5) | (value >> 3);
}

void raster(int x,int y,const uint8_t *data,int w,int h,int fg=255,int bg=0) {
  size_t i=0;
  for (int row=0; row<h; ++row) {
    for (int col=0; col<w; ++col,++i) {
      uint8_t v = (i&1) ? data[i/2]&15 : data[i/2]>>4;
      if (v) canvas.drawPixel(x+col,y+row,gray(bg+(fg-bg)*v/15));
    }
  }
}

void drawText(const Font& f,int x,int y,const char *s,size_t start,size_t end,
              int fg=255,int bg=0) {
  while (start<end) {
    const auto& g = lookup(f,nextGlyph(s,start,end));
    raster(x,y,f.pixels+g.offset,g.width,f.height,fg,bg);
    x+=g.width;
  }
}

void textAt(const Font& f,int x,int cy,const char *s,int fg=255,int bg=0) {
  drawText(f,x,cy-f.height/2,s,0,strlen(s),fg,bg);
}

void center(const Font& f,int cx,int cy,const char *s,int fg=255,int bg=0) {
  textAt(f,cx-measure(f,s)/2,cy,s,fg,bg);
}

void button(int x,int y,int w,int h,const char* caption,bool primary=true) {
  canvas.fillRoundRect(x,y,w,h,h/2,primary ? white : panel);
  center(label,x+w/2,y+h/2,caption,primary ? 0 : 255,primary ? 255 : 26);
}

void chevron(int cx,int cy,int direction,uint16_t color) {
  for (int dx=-1; dx<=1; ++dx) {
    canvas.drawLine(cx+dx-3*direction,cy-6,cx+dx+3*direction,cy,color);
    canvas.drawLine(cx+dx-3*direction,cy+6,cx+dx+3*direction,cy,color);
  }
}

void wifiSymbol(int x,int y,bool online) {
  uint16_t color = online ? white : muted;
  for (int r=6; r<=14; r+=4) {
    for (int a=-46; a<=46; a+=4) {
      float rad = a * 0.01745329f;
      canvas.fillCircle(x+lroundf(r*sinf(rad)),y-lroundf(r*cosf(rad)),1,color);
    }
  }
  canvas.fillCircle(x,y,2,color);
  if (!online) {
    canvas.drawLine(x-10,y-17,x+9,y+1,black);
    canvas.drawLine(x-10,y-16,x+9,y+2,white);
  }
}

// A single finished frame is compared with the previous one in three bands.
// A change in the progress animation never clears the header or buttons.
void flushBand(int y,int bottom) {
  const auto* pixels = (const uint16_t*)canvas.getBuffer();
  int left=320,right=-1,top=bottom,last=-1;
  for (int row=y; row<bottom; ++row) {
    size_t pos = row*320;
    if (!memcmp(previous+pos,pixels+pos,640)) continue;
    for (int col=0; col<320; ++col) {
      if (previous[pos+col]==pixels[pos+col]) continue;
      if (col<left) left=col;
      if (col>right) right=col;
    }
    if (row<top) top=row;
    last=row;
    memcpy(previous+pos,pixels+pos,640);
  }
  if (last<0) return;
  M5.Display.setClipRect(left,top,right-left+1,last-top+1);
  canvas.pushSprite(0,0);
  M5.Display.clearClipRect();
}

void present() {
  if (firstFrame) {
    memcpy(previous,canvas.getBuffer(),320*240*2);
    canvas.pushSprite(0,0);
    firstFrame=false;
  } else {
    flushBand(0,41);
    flushBand(41,190);
    flushBand(190,240);
  }
}

enum class Screen { home, settings, network, confirmErase, opening, setup };
Screen screen = Screen::home;
Layout layout;
uint8_t language = 0;
int volume = 2;
bool sound = true, detailed = false, connected = false;
bool recording = false, busy = false, speakerOn = false;
size_t recorded = 0;
const char *notice = "";
int peak = 0;

void topBar() {
  wifiSymbol(21,27,connected);
  textAt(label,44,20,codes[language]);
  canvas.fillRoundRect(90,4,111,32,16,sound ? white : panel);
  int fg = sound ? 0 : 255;
  int bg = sound ? 255 : 26;
  uint16_t color = sound ? black : white;
  canvas.fillRect(102,17,4,7,color);
  canvas.fillTriangle(104,20,110,13,110,27,color);
  if (sound) {
    canvas.drawLine(113,16,116,20,color);
    canvas.drawLine(116,20,113,24,color);
  } else {
    canvas.drawLine(113,17,119,23,color);
    canvas.drawLine(119,17,113,23,color);
  }
  center(small,157,20,sound ? "Sound ON" : "Muted",fg,bg);
  canvas.fillRoundRect(207,4,107,32,16,panel);
  for (int i=0;i<3;++i) {
    int y=14+i*6;
    canvas.drawFastHLine(219,y,15,white);
    canvas.fillCircle(i==1 ? 230 : 223,y,2,white);
  }
  textAt(small,242,20,"Settings",255,26);
  canvas.drawFastHLine(10,40,300,lineColor);
}

void settingsView() {
  const char* rows[] = {"Sound","Volume","Reply","Answer","Wi-Fi & API"};
  char level[8];
  snprintf(level,sizeof(level),"%d / 3",volume);
  const char* values[] = {sound ? "On" : "Off",level,languages[language],
                         detailed ? "Detailed" : "Short",connected ? "Online" : "Set up"};
  for (int row=0;row<5;++row) {
    int cy=19+row*38;
    textAt(label,15,cy,rows[row]);
    textAt(body,279-measure(body,values[row]),cy,values[row],212);
    if (row==1)
      for (int i=0;i<3;++i)
        canvas.fillRoundRect(188+i*11,cy+6-5*(i+1),7,5*(i+1),2,i<volume ? white : lineColor);
    chevron(298,cy,1,muted);
    if (row<4) canvas.drawFastHLine(14,cy+19,292,lineColor);
  }
  button(9,194,302,40,"Back");
}

void networkView() {
  if (screen==Screen::opening) {
    center(label,160,120,"Starting setup...");
  } else if (screen==Screen::setup) {
    center(label,160,21,"Connect your phone");
    canvas.drawFastHLine(15,41,290,lineColor);
    textAt(small,15,65,"Wi-Fi",180);
    textAt(label,110,65,hotspot.c_str());
    textAt(small,15,97,"Password",180);
    textAt(label,110,97,passcode.c_str());
    center(body,160,137,setupUrl);
    center(small,160,168,saving ? "Saved. Connecting..." :
           formSent ? "Form sent - enter details" : "Open in Safari or use USB",185);
    button(9,194,302,40,"Back",false);
  } else if (screen==Screen::confirmErase) {
    center(label,160,53,"Forget Wi-Fi and API key?");
    center(small,160,85,"You will need to enter both again.",190);
    button(9,139,302,43,"Forget");
    button(9,193,302,41,"Cancel",false);
  } else {
    center(label,160,23,"Wi-Fi & API");
    center(small,160,56,connected ? "Online" : saved.ready() ? "Offline" : "First setup",200);
    button(9,86,302,43,"Set up with phone");
    if (saved.ready()) button(9,139,302,42,"Forget network & key",false);
    button(9,193,302,41,"Back",false);
  }
}

void blossom(uint32_t now) {
  raster(129,70,mark,62,62);
  // Each petal opens along a curved path, a sixth of a turn after its neighbor.
  float phase = (now%1800)*6.2831853f/1800.f;
  for (int i=0;i<6;++i) {
    float a = i*1.04719755f;
    float light = 0.5f+0.5f*cosf(phase-a);
    float pulse = light*light;
    for (int j=0;j<=24;++j) {
      float t=j/24.f;
      float angle=a+(t-0.5f)*(0.37f+0.26f*pulse);
      float curve=sinf(t*3.14159265f);
      float radius=38.f+(4.f+6.f*pulse)*curve+2*t;
      int x=160+lroundf(radius*sinf(angle));
      int y=101-lroundf(radius*cosf(angle));
      int thickness=1+int((1.3f+1.9f*pulse)*curve);
      canvas.fillCircle(x,y,thickness,gray(47+int(208*pulse)));
    }
  }
}

void questionView() {
  uint32_t now=millis();
  if (recording) {
    for (int i=-10; i<=10; ++i) {
      float wave=fabsf(sinf(0.65f*i+now*0.008f));
      int h=3+int((6+peak)*wave*(1.f-0.06f*abs(i)));
      canvas.fillRoundRect(158+11*i,98-h,5,2*h,2,white);
    }
    char elapsed[36];
    snprintf(elapsed,sizeof(elapsed),"Listening    %u / 15 s",unsigned(recorded/rate));
    center(body,160,158,elapsed);
  } else if (layout.count) {
    for (int n=0; n<perPage; ++n) {
      int idx=layout.page*perPage+n;
      if (idx>=layout.count) break;
      Line row=layout.lines[idx];
      drawText(body,12,44+n*21,api.answer,row.begin,row.end);
    }
    char counter[16];
    snprintf(counter,sizeof(counter),"%d / %d",layout.page+1,layout.pages());
    textAt(small,308-measure(small,counter),180,counter,187);
    textAt(small,12,180,notice,187);
  } else if (busy) {
    blossom(now);
    center(small,160,173,notice,200);
  } else {
    if (connected) {
      canvas.fillRoundRect(144,79,32,29,14,white);
      canvas.fillRoundRect(147,78,26,27,12,black);
      canvas.fillRoundRect(151,69,18,32,9,white);
      canvas.fillRect(158,105,4,13,white);
      canvas.fillRoundRect(149,116,22,3,1,white);
    } else wifiSymbol(160,103,false);
    center(body,160,144,connected ? "Tap ASK to speak" :
           saved.ready() ? "Wi-Fi disconnected" : "Connect to Wi-Fi");
    center(small,160,171,notice,190);
  }
  if (busy && !layout.count) {
    button(61,194,198,40,"Cancel",false);
    return;
  }
  if (!connected && !busy && !recording && !layout.count) {
    button(20,194,280,40,"Set up Wi-Fi");
    return;
  }
  bool prev = !recording && layout.page>0;
  bool next = !recording && layout.page+1<layout.pages();
  if (layout.count && !recording) {
    canvas.fillRoundRect(8,194,46,40,19,panel);
    canvas.fillRoundRect(266,194,46,40,19,panel);
    chevron(31,214,-1,prev ? white : lineColor);
    chevron(289,214,1,next ? white : lineColor);
  }
  const char* action = recording ? "SEND" : busy ? "Cancel" : speakerOn ? "Stop voice" :
                       connected ? "ASK" : "Wi-Fi";
  button(61,194,198,40,action,!busy);
}

void paint() {
  canvas.fillScreen(black);
  if (screen==Screen::home) {
    topBar();
    questionView();
  } else if (screen==Screen::settings) settingsView();
  else networkView();
  present();
}
} // namespace pocket
