#include <Arduino.h>
#include "esp_heap_caps.h"
#include <SPI.h>
#include <Wire.h>
#include <TFT_eSPI.h>
#include <XPT2046_Touchscreen.h>
#include <RTClib.h>
#include <Preferences.h>
#include <SD.h>
#include <math.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include <esp_system.h>
#include <TJpg_Decoder.h> 
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
//working cloud  true mirror sync with GitHub (add / remove /
// change), per-file revisions, cache-busting, progress screen with
//cancel, SYNC button, multi-letter reader with word-wrap + scrolling.
//   * Photos (Gallery / Media / Slideshow / Photo Clock) are decoded into
//     the sprite: flicker-free, cover-scaled to 320x240, ~5x faster loading.
//   * Photo Clock: no more black box. Soft gradient shade + shadowed text.
//   * Weather now shows on Ivory Analog, Midnight Analog, Blush Digital
//     and the Photo Clock.
//   * Slideshow clock is truly translucent (real alpha blending).
//   * MJPEG video reader reads in blocks (was byte-by-byte) + colour fix.
//
// Enable LOAD_GFXFF in TFT_eSPI/User_Setup.h. Do NOT include a GFX font header here.
// For extra speed set  #define SPI_FREQUENCY 40000000  in User_Setup.h.
// ESP32-WROOM-32 / ILI9341: TFT CS5 DC27 RST26 SCK18 MISO19 MOSI23
// Touch CS14 (shared TFT SPI), DS1307 SDA21 SCL22
// SD CS25 SCK32 MISO35 MOSI33 (independent HSPI)
static constexpr int W=320, H=240;
static constexpr int TOUCH_CS=14, SD_CS=25;
static constexpr int SD_SCK=32, SD_MISO=35, SD_MOSI=33;
static constexpr uint16_t NAVY=0x10A3, PEACH=0xF59B, ROSE=0xED56;
static constexpr uint16_t WHITE=0xFFFF, BLACK=0x0000;
static constexpr float PI2=6.28318530718f;
// true  = 16-bit sprite (beautiful, 150 KB RAM). false = 8-bit (75 KB RAM).
// If the weather/news downloads fail with low-memory errors, set this to false.
static constexpr bool USE_16BIT_SPRITE=false; // Save heap: photos use direct RGB565 TFT scanlines
TFT_eSPI tft;
TFT_eSprite frame(&tft);
XPT2046_Touchscreen touch(TOUCH_CS);
RTC_DS1307 rtc;
Preferences prefs;
SPIClass sdSPI(HSPI);
bool rtcOK=false, sdOK=false, spriteOK=false;
uint8_t face=0;
bool selector=false, photoPainted=false;
String photoClockPath="/clocks/photo.bmp";
uint32_t lastDanceFrame=0;
uint32_t lastSecond=0, fallbackEpoch=0, fallbackMillis=0;
int lastDisplayedSecond=-1;
const char *faceNames[]={"Midnight Flip","Living Aurora","Ivory Analog","Midnight Analog","Blush Digital","Photo Clock","Disco Bones","Cat Clock"};
const char *days[]={"SUN","MON","TUE","WED","THU","FRI","SAT"};
const char *months[]={"JAN","FEB","MAR","APR","MAY","JUN","JUL","AUG","SEP","OCT","NOV","DEC"};
// Tune these four values if your particular touch panel needs calibration.
static constexpr int TOUCH_X_MIN=200, TOUCH_X_MAX=3900;
static constexpr int TOUCH_Y_MIN=200, TOUCH_Y_MAX=3900;
static constexpr bool SWAP_XY=false, REVERSE_X=true, REVERSE_Y=true;
// ---- Motion tuning (change these, not the code) ----

static constexpr float EYE_GAIN_X=75.0f, EYE_GAIN_Y=65.0f;  // was 27 / 23  (higher = more sensitive)

static constexpr float EYE_MAX_X=26.0f,  EYE_MAX_Y=20.0f;   // eye travel in pixels

static constexpr bool  EYE_INVERT_X=false, EYE_INVERT_Y=true; // Y mirrored. Still wrong? flip true/false

static constexpr float GAME_ACCEL=420.0f, GAME_MAX_SPEED=150.0f; // was 240 / 90

static constexpr bool  GAME_INVERT_X=true, GAME_INVERT_Y=false; // Mirror game horizontal movement only

static constexpr float TILT_DEADZONE=0.015f;

static uint16_t blend565(uint16_t a,uint16_t b,float t); // defined further down

// Recovery record must be declared before Arduino-generated function prototypes.
struct PeachCheckpoint {
  uint32_t magic;
  uint32_t sequence;
  uint32_t remaining;
  uint8_t screen;
  uint8_t running;
  uint8_t reserved[2];
  uint32_t checksum;
};

// ---------- Weather data (shared by clock faces, menu tile and weather screen) ----------
static bool weatherValid=false;
static float weatherTemp=0, weatherFeels=0, weatherWind=0;
static int weatherHumidity=0, weatherCode=0;
static char weatherStatus[48]="Waiting for Wi-Fi";
static uint32_t weatherUpdated=0;
static const char *weatherDescription(int code);

// Fast integer darkening of an RGB565 pixel. keep: 256 = unchanged, 0 = black.
static inline uint16_t darken565(uint16_t p,uint16_t keep){
  uint16_t r=(((p>>11)&31)*keep)>>8, g=(((p>>5)&63)*keep)>>8, b=((p&31)*keep)>>8;
  return (r<<11)|(g<<5)|b;
}
// Flat-bottomed cloud. (x,y) is roughly the cloud's centre, r its size.
static void cloudShape(int x,int y,int r,uint16_t c,uint32_t bg=0x00FFFFFF){
  frame.fillSmoothCircle(x-r*6/10,y+r/10,r*5/10,c,bg);
  frame.fillSmoothCircle(x+r/20,y-r*3/10,r*7/10,c,bg);
  frame.fillSmoothCircle(x+r*7/10,y+r/20,r*5/10,c,bg);
  frame.fillRect(x-r*6/10,y+r/10,r*13/10,r*5/10,c);
}
// Little weather icon drawn from the Open-Meteo weather code.
// bg = background colour for anti-aliasing (default: blend with whatever is underneath).
static void weatherGlyph(int cx,int cy,int r,int code,uint16_t cloudC,uint32_t bg=0x00FFFFFF){
  const uint16_t sun=0xFDA0, rain=0x4DDF, bolt=0xFFE0, snow=0x7DFF;
  auto sunDisc=[&](int sx,int sy,int sr){
    frame.fillSmoothCircle(sx,sy,sr,sun,bg);
    for(int k=0;k<8;k++){
      float a=k*PI2/8.0f;
      frame.drawWideLine(sx+cosf(a)*(sr+2),sy+sinf(a)*(sr+2),sx+cosf(a)*(sr+5),sy+sinf(a)*(sr+5),2,sun,bg);
    }
  };
  if(code==0){sunDisc(cx,cy,r*55/100);return;}
  if(code<=3){
    sunDisc(cx+r*4/10,cy-r*4/10,r*35/100);
    cloudShape(cx-r/10,cy+r/5,r*85/100,cloudC,bg);
    return;
  }
  int cy2=cy-r/4;
  cloudShape(cx,cy2,r*85/100,cloudC,bg);
  int by=cy+r*45/100;
  if(code==45||code==48){
    for(int i=0;i<3;i++)frame.drawFastHLine(cx-r*7/10+(i%2)*3,by+2+i*3,r*13/10-6,cloudC);
  }else if(code>=95){
    frame.fillTriangle(cx+3,by-1,cx-4,by+6,cx+1,by+6,bolt);
    frame.fillTriangle(cx-1,by+5,cx+5,by+5,cx-3,by+13,bolt);
  }else if((code>=71&&code<=77)||code==85||code==86){
    for(int i=0;i<3;i++)frame.fillSmoothCircle(cx-r/3+i*r/3,by+4+(i%2)*4,2,snow,bg);
  }else if((code>=51&&code<=67)||(code>=80&&code<=82)){
    for(int i=0;i<3;i++)
      frame.drawWideLine(cx-r/3+i*r/3,by+2,cx-r/3+i*r/3-2,by+9,2,rain,bg);
  }
}

// ---------- Screen transitions ----------
// slideDir: 0 none, +1 new screen slides in from right, -1 from left, 2 from bottom.
// The new frame simply glides over the old picture: cheap, no second buffer.
static int8_t slideDir=0;
static float easeOut(float t){t=t<0?0:(t>1?1:t);return 1-(1-t)*(1-t)*(1-t);}
void present(){
  if(slideDir){
    const int steps=7;
    for(int i=1;i<steps;i++){
      float e=1-easeOut((float)i/steps);
      if(slideDir==2)frame.pushSprite(0,lroundf(H*e));
      else frame.pushSprite(slideDir>0?lroundf(W*e):-lroundf(W*e),0);
    }
    slideDir=0;
  }
  frame.pushSprite(0,0);
}

void centered(const String &s,int y,int font,uint16_t fg,uint16_t bg) {
  frame.setTextDatum(MC_DATUM);
  frame.setTextColor(fg,bg);
  frame.drawString(s,W/2,y,font);
}
// Centered text that drops to the small font if it would not fit.
static void centeredFit(const String &s,int y,uint16_t fg,uint16_t bg){
  int font=frame.textWidth(s,2)<=300?2:1;
  centered(s,y,font,fg,bg);
}
static void bootHeart(int x,int y,int r){
  frame.fillSmoothCircle(x-r/2,y-r/3,r/2+1,ROSE,NAVY);
  frame.fillSmoothCircle(x+r/2,y-r/3,r/2+1,ROSE,NAVY);
  frame.fillTriangle(x-r,y-r/6,x+r,y-r/6,x,y+r,ROSE);
}
void bootAnimation() {
  const char *msg="Hello Buddy!";
  frame.setTextFont(4); frame.setTextSize(1);
  int width=frame.textWidth(msg,4);
  int x=(W-width)/2, y=(H-frame.fontHeight(4))/2;
  for(int i=0;i<=(int)strlen(msg);i++) {
    frame.fillSprite(NAVY);
    frame.setTextDatum(TL_DATUM); frame.setTextColor(PEACH,NAVY);
    String shown=String(msg).substring(0,i);
    frame.drawString(shown,x,y,4);
    frame.fillRect(x+frame.textWidth(shown,4)+3,y+3,2,23,ROSE);
    frame.pushSprite(0,0);
    delay(i==0?350:115);
  }
  for(int i=0;i<6;i++) {
    frame.fillSprite(NAVY);
    frame.setTextDatum(TL_DATUM); frame.setTextColor(PEACH,NAVY);
    frame.drawString(msg,x,y,4);
    if(i%2==0) frame.fillRect(x+width+3,y+3,2,23,ROSE);
    bootHeart(W/2,y-34,10+(i%2)*3); // heart pulses above the greeting
    frame.pushSprite(0,0); delay(260);
  }
  delay(350);
}
DateTime nowTime() {
  if(rtcOK) return rtc.now();
  return DateTime(fallbackEpoch+(millis()-fallbackMillis)/1000);
}
// Tapered, anti-aliased hand with a short tail. (ox,oy) offsets draw a soft shadow.
void clockHand(int cx,int cy,float angle,int len,float thick,uint16_t color,uint16_t under,int ox=0,int oy=0) {
  float a=angle-PI2/4;
  float ex=cx+ox+cosf(a)*len,ey=cy+oy+sinf(a)*len;
  float tx=cx+ox-cosf(a)*len*0.16f,ty=cy+oy-sinf(a)*len*0.16f;
  frame.drawWedgeLine(tx,ty,ex,ey,thick,thick*0.55f,color,under);
}
void drawAnalog(const DateTime &dt,bool midnight,float sub) {
  uint16_t bg=midnight?0x0862:0xE71C;
  uint16_t dial=midnight?0x18C5:0xFFDF;
  uint16_t mark=midnight?0x7BCF:0xA534;
  uint16_t hand=midnight?0xF79E:0x4208;
  uint16_t accent=midnight?0xF59B:0xB2AA;
  uint16_t shade=midnight?0x0841:0xC618;
  uint16_t track=midnight?0x2104:0xD69A;
  frame.fillSprite(bg);
  const int cx=160,cy=110,r=91;
  // Seconds ring: a thin track with a glowing progress arc (starts at 12 o'clock).
  frame.fillSmoothCircle(cx,cy,r+9,track,bg);
  frame.fillSmoothCircle(cx,cy,r+6,bg,track);
  float secF=dt.second()+sub;
  int sweep=(int)(secF*6.0f);
  if(sweep>=1){
    int end=180+sweep; // drawSmoothArc: 0 deg = 6 o'clock, clockwise
    if(end<=360)frame.drawSmoothArc(cx,cy,r+9,r+6,180,end,accent,track,true);
    else{
      frame.drawSmoothArc(cx,cy,r+9,r+6,180,360,accent,track,false);
      frame.drawSmoothArc(cx,cy,r+9,r+6,0,end-360,accent,track,true);
    }
  }
  frame.fillSmoothCircle(cx,cy,r,dial,bg);
  frame.drawSmoothCircle(cx,cy,r,mark,dial);
  for(int i=0;i<12;i++) {
    float a=i*PI2/12-PI2/4;
    int inner=(i%3==0)?72:79;
    frame.drawWedgeLine(cx+cosf(a)*inner,cy+sinf(a)*inner,
                        cx+cosf(a)*85,cy+sinf(a)*85,
                        (i%3==0)?3.5f:1.6f,(i%3==0)?3.5f:1.6f,mark,dial);
  }
  // Weather cards in the two top corners (temperature+icon left, humidity right).
  if(weatherValid){
    char tt[12];
    frame.fillSmoothRoundRect(4,6,60,66,10,dial,bg);
    weatherGlyph(34,30,15,weatherCode,mark,dial);
    snprintf(tt,sizeof(tt),"%.0f C",weatherTemp);
    frame.setTextDatum(MC_DATUM);frame.setTextColor(hand,dial);
    frame.drawString(tt,34,59,2);
    frame.fillSmoothRoundRect(256,6,60,66,10,dial,bg);
    frame.fillSmoothCircle(286,33,7,0x4DDF,dial);
    frame.fillTriangle(286,19,279,31,293,31,0x4DDF);
    snprintf(tt,sizeof(tt),"%d%%",weatherHumidity);
    frame.drawString(tt,286,59,2);
  }
  float m=dt.minute()+secF/60.0f;
  float hourA=((dt.hour()%12)+m/60.0f)*PI2/12;
  float minA=m*PI2/60;
  float secA=secF*PI2/60;
  // Soft drop shadows first, then the real hands.
  clockHand(cx,cy,hourA,48,8,shade,dial,2,3);
  clockHand(cx,cy,minA,69,5.5f,shade,dial,2,3);
  clockHand(cx,cy,hourA,48,8,hand,dial);
  clockHand(cx,cy,minA,69,5.5f,hand,dial);
  clockHand(cx,cy,secA,76,2,accent,dial);
  frame.fillSmoothCircle(cx,cy,6,accent,dial);
  frame.fillSmoothCircle(cx,cy,2,dial,accent);
  char date[32];
  snprintf(date,sizeof(date),"%s  %02d %s",days[dt.dayOfTheWeek()],dt.day(),months[dt.month()-1]);
  centered(date,224,2,mark,bg);
}
// Flip clock: when a digit changes, the old digit rolls up and out while the
// new one rolls up in from below. Needs ~25 fps for 0.5 s, then idles again.
static char flipShown[5]="----";
static char flipOld[4]={'0','0','0','0'};
static uint32_t flipAt[4]={0,0,0,0};
static bool flipBusy=false;
static constexpr uint32_t FLIP_MS=520;
void drawFlip(const DateTime &dt) {
  uint16_t bg=0x10A3;
  uint16_t card=0x2946;
  uint16_t fg=0xEF5D;
  uint16_t muted=0xAD55;
  uint32_t ms=millis();
  char digits[5];
  snprintf(digits,sizeof(digits),"%02d%02d",dt.hour(),dt.minute());
  bool first=(flipShown[0]=='-');
  for(int i=0;i<4;i++){
    if(first)flipShown[i]=digits[i];
    else if(digits[i]!=flipShown[i]){flipOld[i]=flipShown[i];flipShown[i]=digits[i];flipAt[i]=ms;}
  }
  flipShown[4]=0;
  frame.fillSprite(bg);
  const int xs[4]={12,88,173,249},y=38,cw=67,ch=142;
  frame.setFreeFont(&FreeSansBold24pt7b);
  frame.setTextSize(1);
  frame.setTextDatum(MC_DATUM);
  frame.setTextColor(fg,card);
  flipBusy=false;
  int mid=y+ch/2;
  for(int i=0;i<4;i++) {
    int x=xs[i];
    frame.fillSmoothRoundRect(x,y,cw,ch,8,card,bg);
    float u=flipAt[i]?(ms-flipAt[i])/(float)FLIP_MS:1.0f;
    char d[2]={0,0};
    if(u<1.0f){
      flipBusy=true;
      u=u<0?0:u;
      float e=u*u*(3-2*u);
      d[0]=flipOld[i];   frame.drawString(d,x+cw/2,mid-lroundf(e*ch*0.75f));
      d[0]=flipShown[i]; frame.drawString(d,x+cw/2,mid+lroundf((1-e)*ch*0.75f));
    }else{
      d[0]=flipShown[i]; frame.drawString(d,x+cw/2,mid);
    }
  }
  // Mask anything that rolled outside the cards, then draw the hinge lines.
  frame.fillRect(0,0,W,y,bg);
  frame.fillRect(0,y+ch,W,H-(y+ch),bg);
  for(int i=0;i<4;i++){
    frame.drawFastHLine(xs[i]+2,mid,cw-4,bg);
    frame.drawFastHLine(xs[i]+4,mid+1,cw-8,0x31A8);
  }
  frame.setTextSize(1);
  frame.setFreeFont(NULL);
  frame.fillSmoothCircle(164,94,3,fg,bg);
  frame.fillSmoothCircle(164,124,3,fg,bg);
  char date[40];
  snprintf(date,sizeof(date),"%s  %02d %s %04d",days[dt.dayOfTheWeek()],dt.day(),months[dt.month()-1],dt.year());
  centered(date,213,2,muted,bg);
}
// Living Aurora: a generative clock with a changing palette, drifting ribbons,
// moving fireflies, and occasional short messages. No SD assets required.
static uint32_t auroraSeed=0;
static uint32_t auroraChangeAt=0;
static uint8_t auroraPalette=0;
static const uint16_t auroraBG[]={0x0842,0x18A5,0x2105,0x1084};
static const uint16_t auroraInk[]={0xF7BE,0xF7DE,0xEF7D,0xFF9C};
static const uint16_t auroraA[]={0x65D6,0xB4D6,0xED15,0x7DFA};
static const uint16_t auroraB[]={0xB3B9,0x7DFA,0xB5F9,0xF4B5};
void drawAurora(const DateTime &dt,uint32_t ms) {
  if(!auroraChangeAt || (int32_t)(ms-auroraChangeAt)>=0) {
    auroraPalette=random(4);
    auroraSeed=random(10000);
    auroraChangeAt=ms+random(11000,21000);
  }
  uint16_t bg=auroraBG[auroraPalette],ink=auroraInk[auroraPalette];
  uint16_t a=auroraA[auroraPalette],b=auroraB[auroraPalette];
  frame.fillSprite(bg);
  float t=ms*0.0007f;
  for(int band=0;band<5;band++) {
    uint16_t c=(band%2)?a:b;
    int previousX=0,previousY=0;
    for(int x=0;x<W;x+=4) {
      float yy=38+band*20+19*sinf(x*0.018f+t*(0.6f+band*.09f)+band*1.3f)
               +9*sinf(x*.038f-t*.75f+band);
      int y=(int)yy;
      if(x) frame.drawWideLine(previousX,previousY,x,y,band==0?2:1,c);
      previousX=x;previousY=y;
    }
  }
  // Fireflies: soft halo + bright core.
  for(int i=0;i<14;i++) {
    float k=(auroraSeed%83)*0.11f+i*7.3f;
    int x=(int)(160+148*sinf(t*(.29f+i*.031f)+k));
    int y=(int)(114+94*cosf(t*(.42f+i*.019f)+k*1.7f));
    uint16_t c=(i%2)?a:b;
    if(i%5==0)frame.fillSmoothCircle(x,y,5,blend565(bg,c,0.28f),bg);
    frame.fillSmoothCircle(x,y,(i%5==0)?2:1,c,bg);
  }
  frame.fillSmoothRoundRect(39,78,242,94,14,bg,bg);
  char tm[8];snprintf(tm,sizeof(tm),"%02d:%02d",dt.hour(),dt.minute());
  frame.setTextDatum(MC_DATUM);
  frame.setTextColor(ink,bg);
  frame.drawString(tm,160,116,7);
  char date[32];snprintf(date,sizeof(date),"%s  %02d %s",days[dt.dayOfTheWeek()],dt.day(),months[dt.month()-1]);
  centered(date,155,2,ink,bg);
  const char *captions[]={"A LITTLE MAGIC","STAY CURIOUS","SLOW MOMENTS","JUST BREATHE","MAKE TODAY COUNT"};
  centered(captions[(auroraSeed/17)%5],216,2,ink,bg);
}

void drawBlush(const DateTime &dt) {
  const uint16_t bg=0xEEDB,fg=0x4208,muted=0x9471;
  frame.fillSprite(bg);
  // Soft pastel bubbles for a dreamy, gift-card feel.
  frame.fillSmoothCircle(32,28,46,blend565(bg,PEACH,0.35f),bg);
  frame.fillSmoothCircle(300,215,58,blend565(bg,ROSE,0.30f),bg);
  frame.fillSmoothCircle(285,40,14,blend565(bg,ROSE,0.40f),bg);
  frame.fillSmoothCircle(52,205,9,blend565(bg,PEACH,0.55f),bg);
  char timeStr[8],date[40];
  snprintf(timeStr,sizeof(timeStr),"%02d:%02d",dt.hour(),dt.minute());
  snprintf(date,sizeof(date),"%s  %02d %s",days[dt.dayOfTheWeek()],dt.day(),months[dt.month()-1]);
  frame.setTextDatum(MC_DATUM);
  frame.setTextColor(fg,bg);
  frame.setTextFont(7); frame.setTextSize(1);
  frame.drawString(timeStr,160,100);
  frame.setTextFont(2);
  centered(date,164,2,muted,bg);
  // Weather pill under the date.
  if(weatherValid){
    const uint16_t pill=blend565(bg,WHITE,0.62f);
    frame.fillSmoothRoundRect(40,190,240,38,19,pill,bg);
    weatherGlyph(72,209,12,weatherCode,muted,pill);
    char info[48];
    snprintf(info,sizeof(info),"%.0f C   %s",weatherTemp,weatherDescription(weatherCode));
    frame.setTextDatum(ML_DATUM);frame.setTextColor(fg,pill);
    frame.drawString(info,96,210,2);
  }
}
static bool peachPhoto16Bit=true; // Declared before drawPhotoBMP()

// ---------- BMP photo engine ----------
// Read little-endian fields from a BMP file.
uint16_t bmp16(File &f) { uint16_t v=f.read(); v|=(uint16_t)f.read()<<8; return v; }
uint32_t bmp32(File &f) { uint32_t v=bmp16(f); v|=(uint32_t)bmp16(f)<<16; return v; }
// Immediate feedback for slow SD reads and screen transitions.
static void peachLoading(const char *message){
  tft.fillScreen(0x1025);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(0xF59B,0x1025);
  tft.drawString("Loading resources...",160,104,4);
  tft.setTextColor(0xFFFF,0x1025);
  tft.drawString(message,160,144,2);
  yield();
}
// Decodes an uncompressed 24-bit BMP from the SD card INTO THE SPRITE (not pushed yet).
// Any size up to 1600x1600 is accepted: the picture is scaled to fill the screen
// ("cover": centred, edges cropped, no stretching). Whole rows are read at once.
bool drawPhotoBMP(const char *path) {
  if(!sdOK || !path || !path[0]) return false;
  // Never reject a valid BMP solely because the ESP32 allocated an 8-bit sprite.
  // An 8-bit sprite reduces colour fidelity, but should still display the photo.
  if(!peachPhoto16Bit) Serial.println("BMP: 8-bit sprite active (reduced colour fidelity)");
  File f=SD.open(path,FILE_READ);
  if(!f){Serial.printf("BMP: SD.open failed: %s\n",path);return false;}
  Serial.printf("BMP: opening %s, bytes=%u, spriteDepth=%d\n",path,(unsigned)f.size(),frame.getColorDepth());
  bool ok=false;
  uint8_t *row=nullptr;
  do {
    if(bmp16(f)!=0x4D42) break;
    (void)bmp32(f); (void)bmp32(f);
    uint32_t offset=bmp32(f),dibSize=bmp32(f);
    if(dibSize<40) break;
    int32_t width=(int32_t)bmp32(f),height=(int32_t)bmp32(f);
    uint16_t planes=bmp16(f),depth=bmp16(f);
    uint32_t compression=bmp32(f);
    if(width<=0 || height==0 || height==INT32_MIN || planes!=1 || depth!=24 || compression!=0) break;
    int32_t absH=height<0?-height:height;
    if(width>1600 || absH>1600) break;
    uint32_t rowBytes=((uint32_t)width*3+3)&~3UL;
    row=(uint8_t*)malloc(rowBytes);
    if(!row) break;
    float sc=fmaxf((float)W/width,(float)H/absH);
    int viewW=min((int)width,(int)ceilf(W/sc)),viewH=min((int)absH,(int)ceilf(H/sc));
    int srcX0=((int)width-viewW)/2,srcY0=((int)absH-viewH)/2;
    int lastSy=-1;
    ok=true;
    for(int y=0;y<H;y++) {
      int sy=srcY0+(y*viewH)/H;
      if(sy!=lastSy) {
        int fileY=height>0?(absH-1-sy):sy;
        uint64_t pos=(uint64_t)offset+(uint64_t)fileY*rowBytes;
        if(pos>UINT32_MAX || !f.seek((uint32_t)pos) || f.read(row,rowBytes)<(int)(width*3)) {ok=false;break;}
        lastSy=sy;
      }
      for(int x=0;x<W;x++) {
        const uint8_t *p=row+(srcX0+(x*viewW)/W)*3; // BMP pixels are B,G,R
        frame.drawPixel(x,y,((p[2]&0xF8)<<8)|((p[1]&0xFC)<<3)|(p[0]>>3));
      }
    }
  } while(false);
  if(row) free(row);
  f.close();
  Serial.printf("BMP: %s: %s\n",ok?"decoded":"unsupported header, read error, or out of memory",path);
  return ok;
}
static bool photoUiHidden=false;
// Full-colour photo renderer: uses only one source row and one 320-pixel
// RGB565 output row, NOT a 153600-byte full-screen 16-bit sprite.
// Draws directly to the TFT. UI overlays for these screens must also use TFT.
static bool peachPhotoToTFT(const char *path){
  if(!sdOK || !path || !*path){Serial.println("PHOTO: SD/path unavailable");return false;}
  File f=SD.open(path,FILE_READ);
  if(!f){Serial.printf("PHOTO: cannot open %s\n",path);return false;}
  uint8_t *source=nullptr;
  uint16_t *out=nullptr;
  bool ok=false;
  do{
    if(bmp16(f)!=0x4D42){Serial.println("PHOTO: invalid BMP signature");break;}
    (void)bmp32(f);(void)bmp32(f);
    uint32_t offset=bmp32(f),dib=bmp32(f);
    if(dib<40){Serial.println("PHOTO: unsupported DIB header");break;}
    int32_t width=(int32_t)bmp32(f),height=(int32_t)bmp32(f);
    uint16_t planes=bmp16(f),bpp=bmp16(f);
    uint32_t compression=bmp32(f);
    if(width<1 || width>1600 || height==0 || height==INT32_MIN || abs(height)>1600 || planes!=1 || bpp!=24 || compression!=0){
      Serial.printf("PHOTO: unsupported %ldx%ld, bpp=%u, compression=%lu\n",(long)width,(long)height,bpp,(unsigned long)compression);break;
    }
    int32_t ah=height<0?-height:height;
    uint32_t stride=((uint32_t)width*3+3)&~3UL;
    uint64_t needed=(uint64_t)offset+(uint64_t)stride*(uint32_t)ah;
    if(needed>f.size()){Serial.printf("PHOTO: truncated file %s (need %llu, got %u)\n",path,(unsigned long long)needed,(unsigned)f.size());break;}
    source=(uint8_t*)malloc(stride);
    out=(uint16_t*)malloc(W*sizeof(uint16_t));
    if(!source || !out){Serial.printf("PHOTO: low heap row=%u free=%u largest=%u\n",(unsigned)stride,(unsigned)ESP.getFreeHeap(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));break;}
    // Integer crop-to-fill: avoids distorted pictures and float rounding errors.
    int cropW=width,cropH=ah;
    if((int64_t)width*H>(int64_t)ah*W)cropW=(int)((int64_t)ah*W/H);
    else cropH=(int)((int64_t)width*H/W);
    int left=(width-cropW)/2,top=(ah-cropH)/2;
    int lastY=-1;
    bool swap=tft.getSwapBytes();
    tft.setSwapBytes(true);
    ok=true;
    for(int y=0;y<H;y++){
      int sy=top+(int)((int64_t)y*cropH/H);
      if(sy!=lastY){
        int fy=height>0?ah-1-sy:sy;
        uint32_t at=offset+(uint32_t)fy*stride;
        if(!f.seek(at) || f.read(source,stride)!=(int)stride){
          Serial.printf("PHOTO: SD read error %s y=%d\n",path,y);ok=false;break;
        }
        lastY=sy;
      }
      for(int x=0;x<W;x++){
        const uint8_t *bgr=source+3*(left+(int)((int64_t)x*cropW/W));
        out[x]=(uint16_t)(((bgr[2]&0xF8)<<8)|((bgr[1]&0xFC)<<3)|(bgr[0]>>3));
      }
      tft.pushImage(0,y,W,1,out);
      if((y&15)==0)yield();
    }
    tft.setSwapBytes(swap);
  }while(false);
  if(source)free(source);
  if(out)free(out);
  f.close();
  Serial.printf("PHOTO: %s %s free=%u\n",ok?"OK":"FAILED",path,(unsigned)ESP.getFreeHeap());
  return ok;
}
static void peachTftPill(int x,int y,int w,int h,const String &txt,uint16_t col=0x1025){
  tft.fillRoundRect(x,y,w,h,h/2,col);
  tft.setTextDatum(MC_DATUM);tft.setTextColor(WHITE,col);
  tft.drawString(txt,x+w/2,y+h/2+1,2);
}
static void peachTftPhotoOverlay(const char *right,const char *bottom,bool nav){
  if(photoUiHidden)return;
  peachTftPill(6,5,74,26,"< Back");
  int rw=tft.textWidth(right,2)+24;
  peachTftPill(314-rw,5,rw,26,right);
  if(nav){peachTftPill(6,207,92,28,"< PREV");peachTftPill(222,207,92,28,"NEXT >");}
  if(bottom && *bottom)peachTftPill(108,207,104,28,bottom,0x05A9);
}
// Rounded button drawn on the sprite (blends with whatever photo is beneath).
static void pillSprite(int x,int y,int w,int h,const String &label,uint16_t col=0x1025){
  frame.fillSmoothRoundRect(x,y,w,h,h/2,col);
  frame.setTextDatum(MC_DATUM);frame.setTextColor(WHITE,col);
  frame.drawString(label,x+w/2,y+h/2+1,2);
}
// Shared overlay for Gallery / Media images: small pills instead of full-width bars,
// so the picture stays visible. Tap the middle of the picture to hide them.


static void photoOverlay(const char *rightText,const char *centerLabel,bool canNav){
  if(photoUiHidden) return;
  pillSprite(6,5,74,26,"< Back");
  int w=frame.textWidth(rightText,2)+24;
  pillSprite(314-w,5,w,26,rightText);
  if(canNav){
    pillSprite(6,207,92,28,"< PREV");
    pillSprite(222,207,92,28,"NEXT >");
  }
  if(centerLabel && centerLabel[0]) pillSprite(108,207,104,28,centerLabel,0x05A9);
}
// Fast Photo Clock: render RGB565 scanlines directly to TFT instead of
// expanding a BMP into the 8-bit sprite and reprocessing 76,800 pixels.
// Only refresh when the minute/weather changes or the face is newly opened.
// The normal touch loop remains responsive after each bounded photo read.
static bool drawPhotoClockFast(const DateTime &dt, bool force=false) {
  static int lastMinute=-1, lastHour=-1;
  static uint32_t lastWx=0xFFFFFFFFUL;
  if(!force && photoPainted && lastMinute==dt.minute() &&
     lastHour==dt.hour() && lastWx==weatherUpdated) return false;
  lastMinute=dt.minute();lastHour=dt.hour();lastWx=weatherUpdated;
  slideDir=0; // direct-to-TFT rendering must not be overwritten by sprite transitions
  bool ok=peachPhotoToTFT(photoClockPath.c_str());
  if(!ok){
    tft.fillScreen(0x2965);
    tft.setTextDatum(MC_DATUM);tft.setTextColor(WHITE,0x2965);
    tft.drawString("Photo unavailable",160,65,4);
    tft.drawString("Check SD and Gallery selection",160,95,2);
  }
  // Fullscreen photo: draw ONLY transparent time/date glyphs on top.
  // TFT_eSPI single-argument setTextColor() leaves the photo untouched
  // around the glyphs. A tiny dark offset gives readability without a bar.
  char tm[8], date[40];
  snprintf(tm,sizeof(tm),"%02d:%02d",dt.hour(),dt.minute());
  snprintf(date,sizeof(date),"%s  %02d %s",days[dt.dayOfTheWeek()],dt.day(),months[dt.month()-1]);

  tft.setTextDatum(BL_DATUM);
  tft.setTextColor(BLACK);        // transparent shadow (no background fill)
  tft.drawString(tm,14,207,7);
  tft.setTextColor(WHITE);        // transparent main text
  tft.drawString(tm,12,205,7);

  tft.setTextDatum(BR_DATUM);
  tft.setTextColor(BLACK);
  tft.drawString(date,310,231,2);
  tft.setTextColor(PEACH);
  tft.drawString(date,308,229,2);
  photoPainted=true;
  return true;
}

// THE BONE ARTIST - slow, deliberate clock writing at each minute boundary.
// Native 320x240 vector artwork. No extra fonts or bitmap assets.
static uint8_t danceMove=0;
static uint32_t danceStart=0,danceNext=0,writeStart=0;
static int previousMinute=-1,previousHour=-1;
static char oldClock[5]="0000",newClock[5]="0000";
static uint8_t changedDigits[4],changedCount=0;
static bool writing=false;
// Each digit: prepare 1.1s, erase 2.3s, write 5.7s, admire 0.9s.
static constexpr uint32_t ANTICIPATE_MS=1100, ERASE_MS=2300, DRAW_MS=5700, ADMIRE_MS=900;
static constexpr uint32_t SLOT_MS=ANTICIPATE_MS+ERASE_MS+DRAW_MS+ADMIRE_MS;
static constexpr int DIGIT_X[4]={12,53,112,153};
static constexpr int DIGIT_Y=80,DIGIT_W=33,DIGIT_H=73;
// Standard seven-segment masks for 0..9; 5=0x6D, 6=0x7D, 9=0x6F.
static const uint8_t segmentMask[10]={0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F};
static float clamp01(float v){return v<0?0:(v>1?1:v);}
static float smooth01(float v){v=clamp01(v);return v*v*(3-2*v);}
void bone(int x1,int y1,int x2,int y2,uint16_t col,int thick=3){
  frame.drawWideLine(x1,y1,x2,y2,thick,col);
  frame.fillCircle(x1,y1,thick/2,col);frame.fillCircle(x2,y2,thick/2,col);
}
// Actual stroke-by-stroke drawing. The pen position always lies on the visible stroke.
void drawHandDigit(char ch,int x,int y,float progress,uint16_t col,int &penX,int &penY){
  if(ch<'0'||ch>'9')return;
  int xl=x+5,xr=x+DIGIT_W-5,yt=y+6,ym=y+DIGIT_H/2,yb=y+DIGIT_H-6;
  const int ax[7]={xl,xr,xr,xl,xl,xl,xl},ay[7]={yt,yt,ym,yb,ym,yt,ym};
  const int bx[7]={xr,xr,xr,xr,xl,xl,xr},by[7]={yt,ym,yb,yb,yb,ym,ym};
  uint8_t mask=segmentMask[ch-'0'];int count=0;
  for(int j=0;j<7;j++)if(mask&(1<<j))count++;
  float amount=clamp01(progress)*count;int n=0;
  for(int j=0;j<7;j++){
    if(!(mask&(1<<j)))continue;
    float portion=clamp01(amount-n);
    if(portion>0){
      int ex=ax[j]+lroundf((bx[j]-ax[j])*portion);
      int ey=ay[j]+lroundf((by[j]-ay[j])*portion);
      bone(ax[j],ay[j],ex,ey,col,4);penX=ex;penY=ey;
    }
    n++;
  }
}
// Anatomically inspired skull at pixel scale: cranium, temporal recesses,
// eye sockets, nasal cavity, cheekbones, upper jaw, teeth, separate lower jaw.
void drawDetailedSkull(int x,int y,float tilt,float jaw,uint16_t ivory,uint16_t shadow,uint16_t bg){
  int dx=lroundf(tilt*3);
  x+=dx;
  frame.fillEllipse(x,y-4,19,19,ivory);
  frame.fillRoundRect(x-17,y-10,34,27,8,ivory);
  frame.fillTriangle(x-17,y+5,x-15,y+16,x-7,y+12,ivory);
  frame.fillTriangle(x+17,y+5,x+15,y+16,x+7,y+12,ivory);
  frame.fillRoundRect(x-12,y+9,24,12,4,ivory);
  frame.fillCircle(x-15,y+2,3,shadow);frame.fillCircle(x+15,y+2,3,shadow);
  frame.fillEllipse(x-8,y-2,6,7,bg);frame.fillEllipse(x+8,y-2,6,7,bg);
  frame.fillCircle(x-7,y-3,2,shadow);frame.fillCircle(x+7,y-3,2,shadow);
  frame.fillTriangle(x,y+4,x-4,y+10,x+4,y+10,bg);
  frame.drawFastHLine(x-9,y+16,18,shadow);
  for(int k=-8;k<=8;k+=4)frame.drawFastVLine(x+k,y+16,5,bg);
  int jy=y+21+lroundf(jaw);
  frame.fillRoundRect(x-10,jy,20,6,3,ivory);
  frame.drawFastHLine(x-7,jy+1,14,shadow);
}
// A two-link arm uses inverse kinematics so the elbow bends naturally toward
// the writing point. The small stylus bridges any remaining distance.
void drawReachArm(int sx,int sy,int tx,int ty,uint16_t ivory,uint16_t accent){
  float dx=tx-sx,dy=ty-sy;
  float dist=sqrtf(dx*dx+dy*dy);
  if(dist<1)dist=1;
  const float upper=29,fore=28;
  float ux=dx/dist,uy=dy/dist;
  float reach=fminf(dist,upper+fore-1);
  float along=(upper*upper-fore*fore+reach*reach)/(2*reach);
  float perpendicular=sqrtf(fmaxf(0,upper*upper-along*along));
  int ex=lroundf(sx+ux*along-uy*perpendicular);
  int ey=lroundf(sy+uy*along+ux*perpendicular);
  int wristX=lroundf(sx+ux*reach),wristY=lroundf(sy+uy*reach);
  bone(sx,sy,ex,ey,ivory,4);frame.fillCircle(ex,ey,4,ivory);
  bone(ex,ey,wristX,wristY,ivory,3);
  bone(wristX,wristY,tx,ty,accent,2);
  frame.fillCircle(tx,ty,3,accent);
}
void drawDisco(const DateTime &dt,uint32_t ms){
  const uint16_t bg=0x0842,panel=0x18C5,ivory=0xF79E;
  const uint16_t shadow=0xAD55,accent=0xDDB4;
  if(previousMinute<0){
    snprintf(oldClock,sizeof(oldClock),"%02d%02d",dt.hour(),dt.minute());
    memcpy(newClock,oldClock,sizeof(oldClock));
    previousMinute=dt.minute();previousHour=dt.hour();
  }
  if(!writing && (dt.minute()!=previousMinute || dt.hour()!=previousHour)){
    memcpy(oldClock,newClock,sizeof(oldClock));
    snprintf(newClock,sizeof(newClock),"%02d%02d",dt.hour(),dt.minute());
    changedCount=0;
    for(int i=0;i<4;i++)if(oldClock[i]!=newClock[i])changedDigits[changedCount++]=i;
    previousMinute=dt.minute();previousHour=dt.hour();
    if(changedCount){writing=true;writeStart=ms;}
  }
  if(!writing && (!danceNext || (int32_t)(ms-danceNext)>=0)){
    uint8_t next=random(6);if(next==danceMove)next=(next+1+random(5))%6;
    danceMove=next;danceStart=ms;danceNext=ms+random(3200,6100);
  }
  frame.fillSprite(bg);
  frame.fillSmoothRoundRect(7,58,189,121,10,panel,bg);
  int active=-1,ordinal=-1,penX=190,penY=110;
  uint32_t phase=0;
  if(writing){
    uint32_t elapsed=ms-writeStart;
    ordinal=elapsed/SLOT_MS;
    if(ordinal>=changedCount){writing=false;danceStart=ms;danceNext=ms+1200;}
    else {active=changedDigits[ordinal];phase=elapsed%SLOT_MS;}
  }
  for(int i=0;i<4;i++){
    int px=DIGIT_X[i]+DIGIT_W/2,py=DIGIT_Y;
    if(!writing){drawHandDigit(newClock[i],DIGIT_X[i],DIGIT_Y,1,ivory,px,py);continue;}
    int changeIndex=-1;
    for(int j=0;j<changedCount;j++)if(changedDigits[j]==i)changeIndex=j;
    if(changeIndex<0 || changeIndex<ordinal){
      drawHandDigit(newClock[i],DIGIT_X[i],DIGIT_Y,1,ivory,px,py);
    } else if(changeIndex>ordinal){
      drawHandDigit(oldClock[i],DIGIT_X[i],DIGIT_Y,1,ivory,px,py);
    } else if(phase<ANTICIPATE_MS){
      drawHandDigit(oldClock[i],DIGIT_X[i],DIGIT_Y,1,ivory,px,py);
      penX=DIGIT_X[i]+DIGIT_W/2;penY=DIGIT_Y+8;
    } else if(phase<ANTICIPATE_MS+ERASE_MS){
      drawHandDigit(oldClock[i],DIGIT_X[i],DIGIT_Y,1,ivory,px,py);
      float u=smooth01((float)(phase-ANTICIPATE_MS)/ERASE_MS);
      int wipe=lroundf(u*DIGIT_H);
      frame.fillRect(DIGIT_X[i],DIGIT_Y,DIGIT_W,wipe,panel);
      penX=DIGIT_X[i]+DIGIT_W/2;penY=DIGIT_Y+wipe;
    } else if(phase<ANTICIPATE_MS+ERASE_MS+DRAW_MS){
      float u=smooth01((float)(phase-ANTICIPATE_MS-ERASE_MS)/DRAW_MS);
      penX=DIGIT_X[i]+5;penY=DIGIT_Y+6;
      drawHandDigit(newClock[i],DIGIT_X[i],DIGIT_Y,u,ivory,penX,penY);
    } else {
      drawHandDigit(newClock[i],DIGIT_X[i],DIGIT_Y,1,ivory,px,py);
      penX=px;penY=py;
    }
  }
  frame.fillSmoothCircle(103,105,3,accent,panel);frame.fillSmoothCircle(103,132,3,accent,panel);
  float t=(ms-danceStart)*0.001f,beat=t*8.2f;
  float s=sinf(beat),c=cosf(beat);
  int cx=253,cy=78,lean=0;
  float la=-.3f,ra=.3f,ll=-.2f,rl=.2f;
  if(!writing){
    switch(danceMove){
      case 0:cx+=lroundf(10*sinf(t*3.0f));la=.45f*s;ra=-.45f*s;ll=.5f*s;rl=-.5f*s;break;
      case 1:lean=s>0?4:-4;la=s>0?-1.2f:.2f;ra=c>0?1.2f:-.2f;break;
      case 2:lean=lroundf(5*s);la=s>0?-2.2f:.2f;ra=s>0?.3f:2.2f;break;
      case 3:cy-=lroundf(12*fabsf(s));la=-1.5f+.2f*c;ra=1.5f-.2f*c;break;
      case 4:lean=lroundf(4*s);la=-.6f;ra=.65f*s;ll=.25f;rl=-.3f;break;
      default:cx+=lroundf(5*s);lean=lroundf(6*s);la=1.2f*s;ra=-1.2f*s;break;
    }
  }else{
    float approach=smooth01((float)(ms-writeStart)/900.0f);
    cx-=lroundf(18*approach);cy=78;lean=-4;
    la=.15f;ra=.25f;ll=-.2f;rl=.3f;
  }
  int headX=cx+lean,headY=cy,sx=cx+lean/2,sy=cy+35,hx=cx,hy=cy+77;
  bone(sx,sy,hx,hy,ivory,3);
  bone(sx-14,sy+1,sx+14,sy+1,ivory,3);
  for(int j=0;j<4;j++){
    int yy=sy+10+j*8,wide=13-j*2;
    frame.drawLine(sx-wide,yy,sx-4,yy+4,ivory);
    frame.drawLine(sx+wide,yy,sx+4,yy+4,ivory);
  }
  frame.fillEllipse(hx,hy,12,5,ivory);
  auto limb=[&](int ox,int oy,float angle,int len,int thickness,uint16_t col)->int{
    int x=ox+lroundf(sinf(angle)*len),y=oy+lroundf(cosf(angle)*len);
    bone(ox,oy,x,y,col,thickness);return (x<<16)|(y&0xffff);
  };
  int kl=limb(hx-7,hy,ll,25,4,ivory),kr=limb(hx+7,hy,rl,25,4,ivory);
  int fl=limb((int16_t)(kl>>16),(int16_t)kl,-.2f-ll*.6f,22,3,ivory);
  int fr=limb((int16_t)(kr>>16),(int16_t)kr,.2f-rl*.6f,22,3,ivory);
  frame.drawFastHLine((int16_t)(fl>>16)-7,(int16_t)fl,13,ivory);
  frame.drawFastHLine((int16_t)(fr>>16)-4,(int16_t)fr,13,ivory);
  if(writing && active>=0){
    int r=limb(sx+13,sy,.55f,25,4,ivory);
    limb((int16_t)(r>>16),(int16_t)r,-.3f,23,3,ivory);
    drawReachArm(sx-13,sy,penX,penY,ivory,accent);
  }else{
    int l=limb(sx-13,sy,la,24,4,ivory);
    limb((int16_t)(l>>16),(int16_t)l,la+.2f*s,22,3,ivory);
    int r=limb(sx+13,sy,ra,24,4,ivory);
    limb((int16_t)(r>>16),(int16_t)r,ra-.2f*c,22,3,ivory);
  }
  float jaw=writing?2.0f:1.0f+1.7f*fabsf(s);
  drawDetailedSkull(headX,headY,writing?-.4f:s*.25f,jaw,ivory,shadow,bg);
}

// Eighth face: black-and-white sleeping cat. All artwork is procedural.
void drawDancingCat(const DateTime &dt, uint32_t ms) {
  const uint16_t bg=0xE71C;
  const uint16_t tile=0x2947, ink=0xFFDF;
  const uint16_t blackFur=0x18C3, furEdge=0x39C7, furShadow=0x1082;
  const uint16_t whiteFur=0xFFDF, whiteShade=0xD69A, eye=0x2945;
  const uint16_t nose=0xC2D1, pillow=0xBDB7, pillowEdge=0x9472;
  frame.fillSprite(bg);
  frame.fillSmoothRoundRect(10,58,173,116,14,tile,bg);
  char tm[8]; snprintf(tm,sizeof(tm),"%02d:%02d",dt.hour(),dt.minute());
  frame.setTextDatum(MC_DATUM); frame.setTextColor(ink,tile);
  frame.drawString(tm,96,116,7);
  frame.setTextColor(0xC638,tile);

  uint32_t cycle=ms%35000UL;
  bool awake=(cycle>=31500UL && cycle<33500UL);
  float breath=sinf(ms*0.00135f);
  int rise=lroundf(1.5f*breath);
  int headLift=awake?2:0;
  frame.fillEllipse(252,204,64,6,0xB5B6);
  frame.fillRoundRect(190,181,124,20,9,pillowEdge);
  frame.fillEllipse(252,182,61,15,pillow);
  frame.drawFastHLine(204,193,96,pillowEdge);

  frame.drawWideLine(292,175,301,184,11,blackFur);
  frame.drawWideLine(301,184,269,192,11,blackFur);
  frame.fillCircle(269,192,6,blackFur);
  frame.fillEllipse(263,154-rise,42,29,furEdge);
  frame.fillEllipse(262,154-rise,40,27,blackFur);
  frame.fillEllipse(285,160-rise,20,20,blackFur);
  frame.fillEllipse(265,177-rise,35,11,whiteShade);
  frame.fillEllipse(263,174-rise,34,10,whiteFur);
  frame.fillEllipse(286,179,17,8,whiteFur);
  frame.drawWideLine(236,176,281,178,15,whiteShade);
  frame.drawWideLine(236,173,282,175,14,whiteFur);
  frame.fillEllipse(287,175,13,8,whiteFur);
  frame.drawFastVLine(293,175,5,whiteShade);
  frame.drawFastVLine(289,177,4,whiteShade);

  int hx=224, hy=151-headLift;
  frame.fillTriangle(hx-24,hy-6,hx-21,hy-28,hx-4,hy-20,blackFur);
  frame.fillTriangle(hx+4,hy-20,hx+20,hy-30,hx+24,hy-5,blackFur);
  frame.fillTriangle(hx-18,hy-17,hx-19,hy-25,hx-11,hy-20,0xA294);
  frame.fillTriangle(hx+11,hy-20,hx+18,hy-26,hx+18,hy-17,0xA294);
  frame.fillEllipse(hx,hy,29,24,furEdge);
  frame.fillEllipse(hx,hy,27,23,blackFur);
  frame.fillEllipse(hx+1,hy-3,12,20,whiteFur);
  frame.fillEllipse(hx-12,hy+9,13,10,whiteFur);
  frame.fillEllipse(hx+12,hy+9,13,10,whiteFur);
  frame.fillEllipse(hx,hy+13,17,10,whiteFur);
  if(awake) {
    frame.fillEllipse(hx-12,hy-3,3,4,eye);
    frame.fillEllipse(hx+12,hy-3,3,4,eye);
  } else {
    frame.drawLine(hx-19,hy-2,hx-13,hy+1,eye);
    frame.drawLine(hx-13,hy+1,hx-7,hy-1,eye);
    frame.drawLine(hx+7,hy-1,hx+13,hy+1,eye);
    frame.drawLine(hx+13,hy+1,hx+19,hy-2,eye);
  }
  frame.fillTriangle(hx-4,hy+10,hx+4,hy+10,hx,hy+14,nose);
  frame.drawLine(hx,hy+14,hx,hy+17,eye);
  frame.drawLine(hx,hy+17,hx-4,hy+19,eye);
  frame.drawLine(hx,hy+17,hx+4,hy+19,eye);
  frame.drawLine(hx-13,hy+12,hx-27,hy+9,furShadow);
  frame.drawLine(hx-13,hy+16,hx-27,hy+17,furShadow);
  frame.drawLine(hx+13,hy+12,hx+27,hy+9,furShadow);
  frame.drawLine(hx+13,hy+16,hx+27,hy+17,furShadow);
  frame.fillEllipse(243,177,15,7,whiteShade);
  frame.fillEllipse(243,175,15,7,whiteFur);

  if(!awake) {
    for(int i=0;i<3;i++) {
      float phase=fmodf(ms*0.00018f + i/3.0f,1.0f);
      int zx=266+i*12+lroundf(5*phase);
      int zy=116-i*15-lroundf(18*phase);
      uint16_t zcol=(phase<0.16f || phase>0.85f)?0xA514:0x526A;
      frame.setTextDatum(MC_DATUM);
      frame.setTextColor(zcol,bg);
      frame.drawString(i==2?"Z":"z",zx,zy,2);
    }
  }
}

// Windows 8-inspired touch launcher. All coordinates are in landscape 320x240.
enum ScreenMode : uint8_t { SCREEN_CLOCK, SCREEN_MENU, SCREEN_FACES, SCREEN_ROBOT,
                            SCREEN_STUDY, SCREEN_MEDIA, SCREEN_WIFI, SCREEN_WEATHER, SCREEN_GAME, SCREEN_GALLERY, SCREEN_MEDIA_IMAGES, SCREEN_MEDIA_VIDEOS, SCREEN_MEDIA_DOCUMENT, SCREEN_MEDIA_PIN, SCREEN_MEDIA_SLIDESHOW };
ScreenMode screenMode=SCREEN_CLOCK;
int menuScroll=0;
struct MetroTile { int x,y,w,h; };
const MetroTile metro[8]={
  {4,4,154,112}, {162,4,154,112},
  {4,120,75,56}, {83,120,75,56}, {162,120,75,56}, {241,120,75,56},
  {4,180,154,56}, {162,180,154,56}
};
const char *appNames[8]={"Clock Faces","Weather","Interactive Companion","Focus Timer",
                         "Media Hub","Network Settings","Motion Arcade","Local Gallery"};
const uint16_t appColors[8]={0x2B9F,0x247D,0x05A9,0xD1A4,0xC9B2,0x05D0,0xF3A0,0x4A7D};
static constexpr uint32_t STUDY_TOTAL=25*60;
uint32_t studyRemaining=STUDY_TOTAL,studyLastTick=0;
bool studyRunning=false;
int gameScore=0;

void metroIcon(int id,int cx,int cy,int r){
  const uint16_t c=WHITE;
  int iconId=(id==1?5:id==2?1:id==3?2:id==4?3:id==5?4:id);
  switch(iconId){
    case 0:
      frame.drawCircle(cx,cy,r,c);frame.drawCircle(cx,cy,r-2,c);
      frame.drawWideLine(cx,cy,cx,cy-r*2/3,3,c);
      frame.drawWideLine(cx,cy,cx+r/2,cy+r/3,3,c);
      frame.fillCircle(cx,cy,3,c);break;
    case 1: // robot head
      frame.fillSmoothRoundRect(cx-r,cy-r*2/3,2*r,4*r/3,5,c,appColors[id]);
      frame.fillSmoothCircle(cx-r/2,cy-2,3,appColors[id],c);
      frame.fillSmoothCircle(cx+r/2,cy-2,3,appColors[id],c);
      frame.drawFastHLine(cx-r/3,cy+r/3,2*r/3,appColors[id]);
      frame.drawLine(cx,cy-r*2/3,cx,cy-r, c);frame.fillSmoothCircle(cx,cy-r,2,c,appColors[id]);break;
    case 2: // timer
      frame.drawSmoothCircle(cx,cy,r-2,c,appColors[id]);
      frame.drawWideLine(cx,cy,cx,cy-r+5,2,c);
      frame.drawWideLine(cx,cy,cx+r/2,cy+2,2,c);
      frame.fillRect(cx-5,cy-r-6,10,3,c);break;
    case 3: // bold heart
      frame.fillSmoothCircle(cx-r/2,cy-r/3,r/2,c,appColors[id]);
      frame.fillSmoothCircle(cx+r/2,cy-r/3,r/2,c,appColors[id]);
      frame.fillTriangle(cx-r,cy-r/3,cx+r,cy-r/3,cx,cy+r,c);break;
    case 4: // wifi arcs
      for(int k=0;k<3;k++){
        int rad=r-k*5;
        for(int deg=205;deg<=335;deg+=5){
          float ang=deg*0.0174532925f;
          int xx=cx+lroundf(rad*cosf(ang)),yy=cy+lroundf(rad*sinf(ang));
          frame.fillCircle(xx,yy,1,c);
        }
      }
      frame.fillSmoothCircle(cx,cy+4,3,c,appColors[id]);break;
    case 5: { // weather: sun + cloud
      const int sunX=cx+r/2, sunY=cy-r/2;
      const int sunR=max(5,r/4);
      frame.fillSmoothCircle(sunX,sunY,sunR,c,appColors[id]);
      for(int k=0;k<8;k++){
        float a=k*PI2/8.0f;
        int x1=sunX+lroundf(cosf(a)*(sunR+3));
        int y1=sunY+lroundf(sinf(a)*(sunR+3));
        int x2=sunX+lroundf(cosf(a)*(sunR+7));
        int y2=sunY+lroundf(sinf(a)*(sunR+7));
        frame.drawWideLine(x1,y1,x2,y2,2,c);
      }
      const int cloudY=cy+r/4;
      frame.fillRoundRect(cx-r,cloudY-3,2*r,r/2+7,7,c);
      frame.fillCircle(cx-r/2,cloudY-4,r/3,c);
      frame.fillCircle(cx+2,cloudY-r/3,r/2,c);
      frame.fillCircle(cx+r/2,cloudY-2,r/3,c);
      frame.drawFastHLine(cx-r+7,cloudY+r/2+4,2*r-14,appColors[id]);
      break;
    }
    case 7: // photo gallery
      frame.drawRoundRect(cx-r+5,cy-r+4,2*r-10,2*r-8,3,c);
      frame.drawRoundRect(cx-r+1,cy-r,2*r-10,2*r-8,3,c);
      frame.fillSmoothCircle(cx+r/3,cy-r/3,5,c,appColors[id]);
      frame.fillTriangle(cx-r+8,cy+r-8,cx-3,cy-1,cx+7,cy+r-8,c);
      frame.fillTriangle(cx-3,cy+r-8,cx+r/2,cy-r/4,cx+r-8,cy+r-8,c);break;
    case 6: // gamepad
      frame.fillSmoothRoundRect(cx-r,cy-r/2,2*r,r,9,c,appColors[id]);
      frame.fillRect(cx-r+8,cy-2,14,4,appColors[id]);
      frame.fillRect(cx-r+13,cy-7,4,14,appColors[id]);
      frame.fillSmoothCircle(cx+r/2-4,cy-5,4,appColors[id],c);
      frame.fillSmoothCircle(cx+r/2+5,cy+4,4,appColors[id],c);break;
  }
}
// (drawMenu lives further down, after the weather variables it displays.)
void drawSelector(){
  const uint16_t bg=0x0822,tile=0x2947,selected=0x5A4A;
  frame.fillSprite(bg);
  frame.setTextDatum(TL_DATUM);frame.setTextColor(WHITE,bg);
  frame.drawString("< Start",10,7,2);
  centered("CLOCK FACES",22,2,PEACH,bg);
  for(int i=0;i<8;i++){
    int col=i%2,row=i/2,x=12+col*154,y=39+row*46;
    uint16_t fill=i==face?selected:tile;
    frame.fillSmoothRoundRect(x,y,142,40,8,fill,bg);
    frame.setTextDatum(MC_DATUM);
    // Photo Clock is always labelled red, including when selected.
    frame.setTextColor(i==5?0xF800:(i==face?PEACH:WHITE),fill);
    frame.drawString(faceNames[i],x+71,y+20,2);
  }
  centered("Tap a clock to open",232,1,0xAD97,bg);
  present();
}
void appHeader(const char *title){
  frame.fillSprite(0x1025);
  frame.fillRect(0,0,320,36,0x18A6);
  frame.drawFastHLine(0,36,320,PEACH); // thin accent line
  frame.setTextDatum(TL_DATUM);frame.setTextColor(WHITE,0x18A6);
  frame.drawString("<",12,8,4);frame.drawString(title,46,10,2);
}
// Gallery: SD card /gallery/*.bmp, uncompressed 24-bit BMP files (any size <=1600px).
static int galleryCount=0, galleryIndex=0;
static char galleryPath[160]="";
static bool galleryFound=false;

bool isGalleryBMP(const char *name){
  if(!name)return false;
  size_t n=strlen(name);
  if(n<5)return false;
  const char *ext=name+n-4;
  return ext[0]=='.' && (ext[1]=='b'||ext[1]=='B') &&
    (ext[2]=='m'||ext[2]=='M') && (ext[3]=='p'||ext[3]=='P');
}
void galleryScan(){
  galleryCount=0;galleryFound=false;galleryPath[0]=0;
  if(!sdOK)return;
  File dir=SD.open("/gallery");
  if(!dir || !dir.isDirectory()){if(dir)dir.close();return;}
  File f=dir.openNextFile();
  while(f){
    if(!f.isDirectory() && isGalleryBMP(f.name()))galleryCount++;
    f.close();f=dir.openNextFile();
  }
  dir.close();
  if(galleryIndex>=galleryCount)galleryIndex=0;
}
// Resolve the SD library's filename representation to an actual absolute path.
// Some ESP32 SD versions return a basename, others a full path.
static bool galleryResolvePath(const char *name,char *out,size_t capacity){
  if(!name || !*name || !out || capacity<12)return false;
  const char *base=strrchr(name,'/');
  base=base?base+1:name;
  if(!*base || !isGalleryBMP(base))return false;
  int n=snprintf(out,capacity,"/gallery/%s",base);
  if(n<0 || (size_t)n>=capacity)return false;
  if(SD.exists(out))return true;
  // A few SD implementations return an already-qualified path.
  if(name[0]=='/' && strlen(name)<capacity && SD.exists(name)){
    strcpy(out,name);return true;
  }
  out[0]=0;
  return false;
}
bool gallerySelectFile(int target){
  galleryPath[0]=0;
  if(!sdOK || galleryCount<=0 || target<0 || target>=galleryCount)return false;
  File dir=SD.open("/gallery");
  if(!dir || !dir.isDirectory()){if(dir)dir.close();return false;}
  int found=0;
  File f=dir.openNextFile();
  while(f){
    if(!f.isDirectory() && isGalleryBMP(f.name())){
      if(found==target){
        bool valid=galleryResolvePath(f.name(),galleryPath,sizeof(galleryPath));
        f.close();dir.close();
        if(!valid)Serial.println("Gallery: selected filename could not be resolved");
        return valid;
      }
      found++;
    }
    f.close();f=dir.openNextFile();
  }
  dir.close();return false;
}
// Persist the selected Gallery photo without switching the active clock face.
static bool gallerySetPhotoClock(){
  if(!gallerySelectFile(galleryIndex))return false;
  String selected=String(galleryPath);
  if(!SD.exists(selected.c_str()))return false;
  size_t saved=prefs.putString("photoPath",selected);
  if(saved==0){Serial.println("Gallery: preferences write failed");return false;}
  photoClockPath=selected;
  photoPainted=false;
  Serial.printf("Photo Clock picture set: %s\n",photoClockPath.c_str());
  return true;
}

void drawGallery(){
  peachLoading("Give me a second, I'm on it");
  bool found=gallerySelectFile(galleryIndex);
  bool shown=found && peachPhotoToTFT(galleryPath);
  if(!shown){
    tft.fillScreen(0x1025);tft.setTextDatum(MC_DATUM);tft.setTextColor(WHITE,0x1025);
    tft.drawString(!sdOK?"SD card unavailable":galleryCount==0?"No gallery photos":"Cannot open this BMP",160,110,2);
    if(galleryCount==0)tft.drawString("Add 24-bit BMPs to /gallery",160,145,2);
  }
  char label[32];snprintf(label,sizeof(label),"%d / %d",galleryCount?galleryIndex+1:0,galleryCount);
  peachTftPhotoOverlay(label,galleryCount>0?"SET CLOCK":"",galleryCount>1);
  slideDir=0;
}
void galleryStep(int direction){
  if(galleryCount<=0)return;
  galleryIndex=(galleryIndex+galleryCount+direction)%galleryCount;
  slideDir=direction>0?1:-1;
  drawGallery();
}
static void galleryToast(const char *msg){
  tft.fillRoundRect(50,96,220,48,14,0x05A9);
  tft.setTextDatum(MC_DATUM);tft.setTextColor(WHITE,0x05A9);
  tft.drawString(msg,160,120,2);
}

// Touch keyboard: two editable fields, 2 character layouts, masked password.
static String wifiSSID="",wifiPassword="";
static bool wifiEditPass=false,wifiShift=false;
static uint8_t wifiPage=0;
static bool wifiConnecting=false;
static uint32_t wifiConnectAt=0;
static String wifiNotice="Tap SSID or password to edit";
static const char *wifiRows[2][4]={
  {"qwertyuiop","asdfghjkl","zxcvbnm",""},
  {"1234567890","@#$%&*-_+","./:;!?()",""}
};
void wifiStartConnect(){
  if(!wifiSSID.length()){wifiNotice="Enter an SSID first";return;}
  WiFi.mode(WIFI_STA);
  WiFi.begin(wifiSSID.c_str(),wifiPassword.c_str());
  wifiConnecting=true;wifiConnectAt=millis();wifiNotice="Connecting...";
}
void drawWiFiSetup(){
  appHeader("Network Settings");
  const uint16_t field=0x2947, active=0x05A9;
  frame.fillSmoothRoundRect(8,40,304,30,5,wifiEditPass?field:active,0x1025);
  frame.fillSmoothRoundRect(8,75,304,30,5,wifiEditPass?active:field,0x1025);
  frame.setTextDatum(ML_DATUM);
  frame.setTextColor(WHITE,wifiEditPass?field:active);
  String ss=wifiSSID; if(ss.length()>29)ss="..."+ss.substring(ss.length()-26);
  frame.drawString("SSID: "+ss,14,55,2);
  frame.setTextColor(WHITE,wifiEditPass?active:field);
  String masked="";for(size_t i=0;i<wifiPassword.length() && i<26;i++)masked+='*';
  frame.drawString("PASS: "+masked,14,90,2);
  frame.setTextDatum(MC_DATUM);
  for(int row=0;row<3;row++){
    const char *letters=wifiRows[wifiPage][row];
    int n=strlen(letters),keyW=30;
    int start=(320-n*keyW)/2;
    for(int j=0;j<n;j++){
      int x=start+j*keyW;
      frame.fillSmoothRoundRect(x+1,110+row*29,keyW-2,26,4,0x4253,0x1025);
      char key[2]={wifiShift?(char)toupper(letters[j]):letters[j],0};
      frame.setTextColor(WHITE,0x4253);frame.drawString(key,x+keyW/2,123+row*29,2);
    }
  }
  const char *labels[]={"SHIFT","123/ABC","SPACE","DEL","CONNECT"};
  const int widths[]={52,64,64,40,84};
  int x=4;
  for(int i=0;i<5;i++){
    frame.fillSmoothRoundRect(x,201,widths[i]-3,30,5,i==4?0x05A9:0x2947,0x1025);
    frame.setTextColor(WHITE,i==4?0x05A9:0x2947);
    frame.drawString(labels[i],x+(widths[i]-3)/2,216,1);
    x+=widths[i];
  }
  frame.setTextDatum(MC_DATUM);
  frame.setTextColor(WHITE,0x18A6);
  frame.drawString(WiFi.status()==WL_CONNECTED?"ONLINE":(wifiConnecting?"...":"OFFLINE"),269,18,1);
  present();
}
void wifiKeyPress(int x,int y){
  if(y>=40 && y<72){wifiEditPass=false;drawWiFiSetup();return;}
  if(y>=75 && y<107){wifiEditPass=true;drawWiFiSetup();return;}
  String &target=wifiEditPass?wifiPassword:wifiSSID;
  if(y>=110 && y<197){
    int row=(y-110)/29;
    if(row<3){
      const char *letters=wifiRows[wifiPage][row];int n=strlen(letters);
      int start=(320-n*30)/2;
      int j=(x-start)/30;
      if(x>=start && j>=0 && j<n && target.length()<(wifiEditPass?63:32)){
        char c=letters[j];if(wifiShift)c=toupper(c);
        target+=c;
      }
    }
  }else if(y>=201){
    int boundaries[]={56,120,184,224,308};
    int i=0;while(i<5 && x>=boundaries[i])i++;
    if(i==0)wifiShift=!wifiShift;
    if(i==1)wifiPage=1-wifiPage;
    if(i==2 && target.length()<(wifiEditPass?63:32))target+=' ';
    if(i==3 && target.length())target.remove(target.length()-1);
    if(i==4)wifiStartConnect();
  }
  drawWiFiSetup();
}
void wifiTick(){
  if(!wifiConnecting)return;
  if(WiFi.status()==WL_CONNECTED){
    wifiConnecting=false;wifiNotice="Connected";
    prefs.putString("ssid",wifiSSID);
    prefs.putString("pass",wifiPassword);
    Serial.print("WiFi connected. IP: ");Serial.println(WiFi.localIP());
    if(screenMode==SCREEN_WIFI)drawWiFiSetup();
  }else if(millis()-wifiConnectAt>15000){
    wifiConnecting=false;wifiNotice="Connection timed out";
    Serial.println("WiFi connection timed out");
    if(screenMode==SCREEN_WIFI)drawWiFiSetup();
  }
}

void openMenu();
void drawApp();
// --- Peach services: RTC NTP sync, Kaduwela weather, MPU6050, pet sensor ---
static bool ntpSynced=false;
static bool ntpConfigured=false;
static bool wifiWasConnected=false;
static uint32_t nextNtpAttempt=0, nextWeatherAttempt=0;
static constexpr uint8_t MPU_ADDR=0x69, PET_PIN=4;
static bool mpuOK=false;
static float baseX=0,baseY=0,tiltX=0,tiltY=0, motion=0;
static uint32_t lastMotionSample=0;
static bool petDown=false,petLongDone=false;
static uint32_t petDownAt=0,petFirstTap=0;
static uint32_t emotionUntil=0;
static uint8_t emotion=0; // Emo enum below
enum Emo : uint8_t { EM_NEUTRAL,EM_HAPPY,EM_ANGRY,EM_STARTLED,EM_SLEEPY,EM_LOVE,

                     EM_SAD,EM_DIZZY,EM_WINK,EM_SUSPICIOUS,EM_EXCITED,EM_BLUSH };

static float tiltZ=1;

static uint32_t lastInteract=0, shakeWindow=0, robotNextAuto=0;

static uint8_t shakeCount=0;
// Peach Arcade owns the game state.
static int trapLevel=1,trapLives=3;
static uint32_t trapInvulnUntil=0;
static uint32_t gameLast=0;
static float ballX=160,ballY=120,velX=0,velY=0;
static int targetX=160,targetY=110;
static const char *motivation[]={"One step at a time","You've got this!","Stay focused","Small steps, big dreams","Progress over perfection","Keep going!"};

// Peach Daily: Wi-Fi-only, popup in Robot Mode. Headlines are cached from RSS
// by a background task; built-in wellness, motivation and facts rotate too.
static const char *robotTips[]={
  "MOTIVATION|Tiny progress is still progress.",
  "WELLNESS|Take a stretch break!",
  "FUN FACT|Octopuses have three hearts!",
  "MOTIVATION|Your next great idea starts small.",
  "WELLNESS|Rest your eyes regularly.",
  "FUN FACT|Honeybees communicate by dancing.",
  "MOTIVATION|One step at a time. You've got this!",
  "WELLNESS|Drink some water and breathe slowly.",
  "FUN FACT|Sea otters sometimes hold hands while sleeping."
};
static String peachHeadlines[8];
static uint8_t peachHeadlineCount=0, peachHeadlineCursor=0;
static uint32_t peachNextFetch=0, peachLastPopupCycle=0;
static bool peachPopupActive=false;
static String peachPopupText, peachPopupCategory;
static uint32_t peachPopupStarted=0;
static uint8_t peachTipCursor=0, peachCategoryCursor=0;
static bool peachFeedBieber=true;
static SemaphoreHandle_t peachMutex=NULL; // guards peachHeadlines (task vs UI)

static String peachXmlDecode(String s){
  s.replace("&amp;","&"); s.replace("&quot;","\"");
  s.replace("&apos;","'"); s.replace("&#39;","'");
  s.replace("&lt;","<"); s.replace("&gt;",">");
  s.replace("&nbsp;"," ");
  return s;
}
static String peachCleanHeadline(String s){
  s.replace("<![CDATA[",""); s.replace("]]>","");
  s=peachXmlDecode(s);
  String out="";bool inTag=false;
  for(size_t i=0;i<s.length() && out.length()<155;i++){
    char c=s[i];
    if(c=='<'){inTag=true;continue;}
    if(c=='>'){inTag=false;continue;}
    if(!inTag && (uint8_t)c>=32)out+=c;
  }
  out.trim();
  int suffix=out.lastIndexOf(" - ");
  if(suffix>38)out=out.substring(0,suffix);
  if(out.length()>98)out=out.substring(0,95)+"...";
  return out;
}
static void peachFetchNews(){
  if(WiFi.status()!=WL_CONNECTED || screenMode!=SCREEN_ROBOT)return;
  const char *url=peachFeedBieber
    ? "https://news.google.com/rss/search?q=Justin+Bieber&hl=en-US&gl=US&ceid=US:en"
    : "https://news.google.com/rss/search?q=US+celebrity+entertainment&hl=en-US&gl=US&ceid=US:en";
  peachFeedBieber=!peachFeedBieber;
  WiFiClientSecure client;
  client.setInsecure(); // Prototype TLS: use CA validation for production.
  HTTPClient http;
  http.setTimeout(3500);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if(!http.begin(client,url))return;
  int status=http.GET();
  if(status==200){
    WiFiClient *stream=http.getStreamPtr();
    String xml;xml.reserve(22000);
    uint32_t started=millis();
    while(xml.length()<22000 && millis()-started<3500){
      while(stream->available() && xml.length()<22000){xml+=(char)stream->read();}
      if(!http.connected() && !stream->available())break;
      delay(1);
    }
    int cursor=xml.indexOf("<item>");
    int added=0;
    while(cursor>=0 && added<4){
      int itemEnd=xml.indexOf("</item>",cursor);
      if(itemEnd<0)break;
      int start=xml.indexOf("<title>",cursor);
      int end=start>=0?xml.indexOf("</title>",start):-1;
      if(start>=0 && end>start && end<itemEnd){
        String headline=peachCleanHeadline(xml.substring(start+7,end));
        if(headline.length()>15){
          String entry=String(peachFeedBieber?"GOSSIP|":"JUSTIN BIEBER|")+headline;
          if(peachMutex)xSemaphoreTake(peachMutex,portMAX_DELAY);
          uint8_t slot=peachHeadlineCount<8?peachHeadlineCount++:(peachHeadlineCursor++%8);
          peachHeadlines[slot]=entry;
          if(peachMutex)xSemaphoreGive(peachMutex);
          added++;
        }
      }
      cursor=xml.indexOf("<item>",itemEnd+7);
    }
    Serial.printf("Peach RSS: cached %d headlines (HTTP 200)\n",added);
  }else Serial.printf("Peach RSS: HTTP %d; using existing cached headlines\n",status);
  http.end();
}
static void peachUpdatePopup(uint32_t now){
  if(screenMode!=SCREEN_ROBOT || WiFi.status()!=WL_CONNECTED){
    peachPopupActive=false;
    peachLastPopupCycle=0;
    return;
  }
  if(peachPopupActive && now-peachPopupStarted>=20000UL)peachPopupActive=false;
  uint32_t cycle=now/60000UL;
  if(peachLastPopupCycle==0){peachLastPopupCycle=cycle;return;}
  if(cycle==peachLastPopupCycle)return;
  peachLastPopupCycle=cycle;
  bool chooseNews=(peachCategoryCursor++%2==0) && peachHeadlineCount>0;
  if(chooseNews){
    String item;
    if(peachMutex)xSemaphoreTake(peachMutex,portMAX_DELAY);
    item=peachHeadlines[peachHeadlineCursor++%peachHeadlineCount];
    if(peachMutex)xSemaphoreGive(peachMutex);
    int sep=item.indexOf('|');
    peachPopupCategory=sep>=0?item.substring(0,sep):"NEWS";
    peachPopupText=sep>=0?item.substring(sep+1):item;
  }else{
    String item=robotTips[peachTipCursor++%(sizeof(robotTips)/sizeof(robotTips[0]))];
    int sep=item.indexOf('|');
    peachPopupCategory=item.substring(0,sep);
    peachPopupText=item.substring(sep+1);
  }
  peachPopupStarted=now;
  peachPopupActive=true;
}
static void peachDrawPopup(uint32_t now){
  if(!peachPopupActive || emotion!=0 || WiFi.status()!=WL_CONNECTED)return;
  uint32_t elapsed=now-peachPopupStarted;
  if(elapsed>=20000)return; // visible for 20 s, with a 250 ms slide in/out
  float fraction=1.0f;
  if(elapsed<250)fraction=elapsed/250.0f;
  else if(elapsed>19750)fraction=(20000-elapsed)/250.0f;
  fraction=1-(1-fraction)*(1-fraction); // ease-out
  int y=240-(int)(72*fraction);
  frame.fillSmoothRoundRect(9,y,302,68,12,0x2148,BLACK);
  frame.drawRoundRect(9,y,302,68,12,0x5B0E);
  frame.setTextDatum(TL_DATUM);
  frame.setTextColor(WHITE,0x2148);
  String text=peachPopupText;
  for(int line=0;line<2 && text.length();line++){
    int n=min(45,(int)text.length());
    if(n<(int)text.length()){
      int space=text.lastIndexOf(' ',n);
      if(space>20)n=space;
    }
    String part=text.substring(0,n);part.trim();
    frame.drawString(part,19,y+23+line*16,1);
    text=text.substring(n);text.trim();
  }
}

static float clampf(float v,float lo,float hi){return v<lo?lo:(v>hi?hi:v);}
// Live-tile launcher: the Clocks tile shows the time, the Weather tile the temperature.
void drawMenu(){
  const uint16_t bg=0x0822;
  frame.fillSprite(bg);
  DateTime dt=nowTime();
  const char *shortName[]={"CLOCKS","WEATHER","COMPANION","FOCUS TIMER","MEDIA HUB","NETWORK","MOTION ARCADE","LOCAL GALLERY"};
  for(int i=0;i<8;i++){
    MetroTile t=metro[i];
    uint16_t col=appColors[i];
    frame.fillSmoothRoundRect(t.x,t.y,t.w,t.h,9,col,bg);
    frame.drawFastHLine(t.x+9,t.y+1,t.w-18,blend565(col,WHITE,0.28f)); // soft top highlight
    bool big=t.h>80;
    int cx=t.x+t.w/2, cy=t.y+(big?44:20);
    if(i==0){
      char tm[8];snprintf(tm,sizeof(tm),"%02d:%02d",dt.hour(),dt.minute());
      frame.setFreeFont(&FreeSansBold18pt7b);
      frame.setTextDatum(MC_DATUM);frame.setTextColor(WHITE,col);
      frame.drawString(tm,cx,cy+2);
      frame.setFreeFont(NULL);
    }else metroIcon(i,cx,cy,big?23:13);
    frame.setTextColor(WHITE,col);
    if(i==1 && weatherValid){
      char tt[12];snprintf(tt,sizeof(tt),"%.0f C",weatherTemp);
      frame.setTextDatum(ML_DATUM);frame.drawString(shortName[i],t.x+12,t.y+t.h-12,2);
      frame.setTextDatum(MR_DATUM);frame.drawString(tt,t.x+t.w-12,t.y+t.h-12,2);
    }else{
      frame.setTextDatum(MC_DATUM);
      frame.drawString(shortName[i],cx,t.y+t.h-12,t.w>100?2:1);
    }
  }
  present();
}
static uint16_t neonColor(uint32_t ms){
  float phase=fmodf(ms/1800000.0f,1.0f)*6.0f;
  float r=0,g=0,b=0;int sector=(int)phase;float f=phase-sector;
  switch(sector){case 0:r=1;g=f;break;case 1:r=1-f;g=1;break;
    case 2:g=1;b=f;break;case 3:g=1-f;b=1;break;
    case 4:r=f;b=1;break;default:r=1;b=1-f;break;}
  return tft.color565((int)(r*255),(int)(g*255),(int)(b*255));
}
static void setEmotion(uint8_t e,uint32_t duration){emotion=e;emotionUntil=millis()+duration;}
static bool mpuRead(float &x,float &y,float &z){
  Wire.beginTransmission(MPU_ADDR);Wire.write(0x3B);
  if(Wire.endTransmission(false)!=0)return false;
  if(Wire.requestFrom((int)MPU_ADDR,6,true)!=6)return false;
  int16_t ax=(int16_t)((Wire.read()<<8)|Wire.read());
  int16_t ay=(int16_t)((Wire.read()<<8)|Wire.read());
  int16_t az=(int16_t)((Wire.read()<<8)|Wire.read());
  x=ax/16384.0f;y=ay/16384.0f;z=az/16384.0f;return true;
}
static void calibrateMPU(){
  if(!mpuOK)return;
  float xx=0,yy=0,zz=0;int n=0;
  for(int i=0;i<35;i++){float x,y,z;if(mpuRead(x,y,z)){xx+=x;yy+=y;n++;}delay(8);}
  if(n){baseX=xx/n;baseY=yy/n;}
}
static void initMPU(){
  Wire.beginTransmission(MPU_ADDR);Wire.write(0x6B);Wire.write(0);
  mpuOK=(Wire.endTransmission()==0);
  if(mpuOK)calibrateMPU();
  Serial.println(mpuOK?"MPU6050 ready (0x69)":"MPU6050 not found at 0x69");
}
static void updateMotion(){

  if(!mpuOK || millis()-lastMotionSample<30)return;

  uint32_t now=millis();lastMotionSample=now;

  float x,y,z;

  if(!mpuRead(x,y,z))return;

  float dx=x-baseX, dy=y-baseY;

  if(fabsf(dx)<TILT_DEADZONE)dx=0;

  if(fabsf(dy)<TILT_DEADZONE)dy=0;

  tiltX=tiltX*.55f+dx*.45f;            // was .8/.2 = laggy

  tiltY=tiltY*.55f+dy*.45f;

  tiltZ=tiltZ*.7f+z*.3f;

  float magnitude=sqrtf(x*x+y*y+z*z);

  motion=motion*.75f+fabsf(magnitude-1.0f)*.25f;

  if(motion>.18f)lastInteract=now;     // any movement wakes Peach up

  if(screenMode!=SCREEN_ROBOT)return;

  // Robot-only shake detection: keep game tilt sensitivity unchanged.
  // Hysteresis prevents one long vibration from counting as repeated shakes.
  static uint32_t lastShake=0;
  static bool shakeArmed=true;
  static constexpr float SHAKE_TRIGGER=0.65f; // Increase if still too sensitive
  static constexpr float SHAKE_RESET=0.20f;
  static constexpr uint32_t SHAKE_COOLDOWN_MS=1200UL;
  static constexpr uint32_t SHAKE_WINDOW_MS=4000UL;

  if(motion<SHAKE_RESET)shakeArmed=true;
  if(shakeArmed && motion>SHAKE_TRIGGER && now-lastShake>SHAKE_COOLDOWN_MS){
    shakeArmed=false;
    lastShake=now;
    if(now-shakeWindow>SHAKE_WINDOW_MS){shakeWindow=now;shakeCount=0;}
    if(++shakeCount>=3){
      setEmotion(EM_DIZZY,3500);
      shakeCount=0;
      shakeWindow=now;
    }else if(emotion==EM_NEUTRAL || emotion==EM_SLEEPY){
      setEmotion(EM_STARTLED,1400);
    }
  }

  // Do not use the absolute Z-axis sign to trigger dizzy eyes.
  // The MPU6050 may be installed with its Z-axis facing downward,
  // which would otherwise trigger a perpetual "upside-down" reaction.
  // Deliberate shake detection above remains active.

}
static void updatePet(){

  bool down=digitalRead(PET_PIN)==HIGH;

  uint32_t now=millis();

  static bool loveDone=false;

  if(down && !petDown){petDownAt=now;petLongDone=false;loveDone=false;lastInteract=now;}

  if(down && !petLongDone && now-petDownAt>=650){          // hold = happy

    petLongDone=true;if(screenMode==SCREEN_ROBOT)setEmotion(EM_HAPPY,2800);

    petFirstTap=0;

  }

  if(down && petLongDone && !loveDone && now-petDownAt>=2200){ // keep holding = love

    loveDone=true;if(screenMode==SCREEN_ROBOT)setEmotion(EM_LOVE,4500);

  }

  if(!down && petDown && !petLongDone && now-petDownAt<600){

    if(petFirstTap && now-petFirstTap<420){                // double tap = angry

      if(screenMode==SCREEN_ROBOT)setEmotion(EM_ANGRY,2600);

      else if(screenMode!=SCREEN_CLOCK)openMenu();

      petFirstTap=0;

    }else petFirstTap=now;

  }

  if(petFirstTap && !down && now-petFirstTap>=450){        // lone single tap = wink

    petFirstTap=0;

    if(screenMode==SCREEN_ROBOT)setEmotion(EM_WINK,1100);

  }

  petDown=down;

  if(emotion && (int32_t)(now-emotionUntil)>=0)emotion=0;

}
// Parse a numeric JSON field inside the "current" object.
static bool jsonNumber(const String &json,const char *key,float &value){
  String needle=String("\"")+key+"\"";
  int currentPos=json.indexOf("\"current\"");
  if(currentPos<0)return false;
  int objectStart=json.indexOf('{',currentPos);
  if(objectStart<0)return false;
  int objectEnd=json.indexOf('}',objectStart);
  if(objectEnd<0)return false;
  int p=json.indexOf(needle,objectStart);
  if(p<0 || p>=objectEnd)return false;
  p+=needle.length();
  while(p<(int)json.length() && isspace((unsigned char)json[p]))p++;
  if(p>=(int)json.length() || json[p]!=':')return false;
  p++;
  while(p<(int)json.length() && isspace((unsigned char)json[p]))p++;
  if(p>=(int)json.length() || !(json[p]=='-' || json[p]=='+' || json[p]=='.' || isDigit(json[p])))return false;
  value=json.substring(p).toFloat();
  return isfinite(value);
}
// Runs inside a background task (core 0) so the display never freezes.
// It must NOT draw; the UI loop redraws the weather screen every 500 ms.
static void fetchWeather(){
  if(WiFi.status()!=WL_CONNECTED){snprintf(weatherStatus,sizeof(weatherStatus),"Wi-Fi not connected");return;}
  // Weather is public data. Try plain HTTP first to avoid a large TLS heap
  // allocation on ESP32-WROOM-32; fall back to HTTPS if HTTP is unavailable.
  const char *path="/v1/forecast?latitude=6.93&longitude=79.98&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m&timezone=Asia%2FColombo";
  const String hosts[]={String("http://api.open-meteo.com")+path,String("https://api.open-meteo.com")+path};
  int status=-1;
  String body;
  for(int attempt=0;attempt<2;attempt++){
    if(WiFi.status()!=WL_CONNECTED)break;
    Serial.printf("Weather attempt %d: %s, heap=%u largest=%u\n",attempt+1,
                  attempt==0?"HTTP":"HTTPS",(unsigned)ESP.getFreeHeap(),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    HTTPClient http;
    http.setConnectTimeout(9000);
    http.setTimeout(12000);
    if(attempt==0){
      WiFiClient client;
      if(!http.begin(client,hosts[attempt])){Serial.println("Weather HTTP begin failed");continue;}
      status=http.GET();
      if(status==200)body=http.getString();
      else Serial.printf("Weather HTTP status=%d (%s)\n",status,http.errorToString(status).c_str());
      http.end();
    }else{
      WiFiClientSecure client;
      client.setInsecure(); // Existing firmware uses insecure TLS for public feeds.
      client.setHandshakeTimeout(12);
      client.setTimeout(12000);
      if(!http.begin(client,hosts[attempt])){Serial.println("Weather HTTPS begin failed");continue;}
      status=http.GET();
      if(status==200)body=http.getString();
      else Serial.printf("Weather HTTPS status=%d (%s)\n",status,http.errorToString(status).c_str());
      http.end();
    }
    if(status==200)break;
    delay(350);
  }
  if(status==200){
    Serial.printf("Weather response: HTTP %d, %u bytes\n",status,(unsigned)body.length());
    float temp,feels,hum,wind,code;
    if(jsonNumber(body,"temperature_2m",temp) && jsonNumber(body,"relative_humidity_2m",hum)
       && jsonNumber(body,"apparent_temperature",feels) && jsonNumber(body,"wind_speed_10m",wind)
       && jsonNumber(body,"weather_code",code)){
      weatherTemp=temp;weatherFeels=feels;weatherHumidity=(int)hum;
      weatherWind=wind;weatherCode=(int)code;weatherValid=true;
      weatherUpdated=millis();snprintf(weatherStatus,sizeof(weatherStatus),"Updated");
    }else{
      snprintf(weatherStatus,sizeof(weatherStatus),"Invalid weather data");
      Serial.println("Weather parse failed; complete response:");
      Serial.println(body);
    }
  }else{
    snprintf(weatherStatus,sizeof(weatherStatus),"Weather HTTP %d",status);
    Serial.printf("Weather failed after both protocols; heap=%u largest=%u\n",
      (unsigned)ESP.getFreeHeap(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  }
}
static volatile bool weatherBusy=false, newsBusy=false;
static void weatherTask(void *){fetchWeather();weatherBusy=false;vTaskDelete(NULL);}
static void newsTask(void *){peachFetchNews();newsBusy=false;vTaskDelete(NULL);}
static void startWeatherFetch(){
  if(weatherBusy)return;
  weatherBusy=true;
  if(xTaskCreatePinnedToCore(weatherTask,"weather",12288,NULL,1,NULL,0)!=pdPASS)weatherBusy=false;
}
static void startNewsFetch(){
  if(newsBusy)return;
  newsBusy=true;
  if(xTaskCreatePinnedToCore(newsTask,"news",12288,NULL,1,NULL,0)!=pdPASS)newsBusy=false;
}
static void updateOnlineServices(){
  bool connected=WiFi.status()==WL_CONNECTED;
  if(!connected){
    if(wifiWasConnected){ntpConfigured=false;ntpSynced=false;}
    wifiWasConnected=false;
    return;
  }
  if(!wifiWasConnected){
    wifiWasConnected=true;
    ntpConfigured=false;ntpSynced=false;nextNtpAttempt=0;
    nextWeatherAttempt=0;
    Serial.println("Wi-Fi connected: starting time and weather services");
  }
  uint32_t ms=millis();
  if(!ntpConfigured){
    configTime(19800,0,"pool.ntp.org","time.google.com","time.cloudflare.com");
    ntpConfigured=true;
    Serial.println("NTP started (Asia/Colombo, UTC+05:30)");
  }
  if(!ntpSynced && (int32_t)(ms-nextNtpAttempt)>=0){
    nextNtpAttempt=ms+1000;
    time_t utcNow=time(nullptr);
    if(utcNow>1760000000){
      struct tm localNow;
      localtime_r(&utcNow,&localNow);
      if(localNow.tm_year+1900>=2025){
        DateTime correctTime(localNow.tm_year+1900,localNow.tm_mon+1,
          localNow.tm_mday,localNow.tm_hour,localNow.tm_min,localNow.tm_sec);
        if(rtcOK){
          rtc.adjust(correctTime);
          DateTime verify=rtc.now();
          Serial.printf("RTC set: %04d-%02d-%02d %02d:%02d:%02d; readback: %04d-%02d-%02d %02d:%02d:%02d\n",
            correctTime.year(),correctTime.month(),correctTime.day(),correctTime.hour(),correctTime.minute(),correctTime.second(),
            verify.year(),verify.month(),verify.day(),verify.hour(),verify.minute(),verify.second());
        }else{
          fallbackEpoch=correctTime.unixtime();fallbackMillis=ms;
          Serial.println("DS1307 unavailable: software clock set from NTP");
        }
        ntpSynced=true;lastDisplayedSecond=-1;
        Serial.println("NTP synchronization complete; no further RTC writes this connection");
      }
    }
  }
  // One download at a time keeps heap usage low (each HTTPS session needs ~40 KB).
  if(screenMode==SCREEN_ROBOT && (int32_t)(ms-peachNextFetch)>=0 && !weatherBusy){
    peachNextFetch=ms+900000UL; // alternate feeds every 15 min
    startNewsFetch();
  }
  if((int32_t)(ms-nextWeatherAttempt)>=0 && !newsBusy){
    nextWeatherAttempt=ms+(weatherValid?900000UL:60000UL);
    startWeatherFetch();
  }
}
static const char *weatherDescription(int code){
  if(code==0)return "Clear sky";if(code<=3)return "Partly cloudy";
  if(code==45 || code==48)return "Fog";if(code<=57)return "Drizzle";
  if(code<=67)return "Rain";if(code<=77)return "Snow";
  if(code<=82)return "Rain showers";if(code<=86)return "Snow showers";
  if(code>=95)return "Thunderstorm";return "Cloudy";
}
static void drawWeatherScreen(){
  appHeader("Weather");
  frame.setTextDatum(MC_DATUM);
  if(!weatherValid){frame.setTextColor(WHITE,0x1025);
    frame.drawString("Waiting for GPS...",160,102,2);
    frame.drawString(weatherStatus,160,137,2);
    frame.drawString("Wi-Fi required",160,188,2);
  }else{
    char temp[20];snprintf(temp,sizeof(temp),"%.1f C",weatherTemp);
    frame.setTextColor(0xFFDF,0x1025);frame.drawString(temp,160,83,7);
    frame.setTextColor(0x9F7F,0x1025);
    frame.drawString(weatherDescription(weatherCode),160,128,4);
    char info[64];snprintf(info,sizeof(info),"Feels %.1f C   Humidity %d%%",weatherFeels,weatherHumidity);
    frame.setTextColor(WHITE,0x1025);frame.drawString(info,160,168,2);
    snprintf(info,sizeof(info),"Wind %.1f km/h",weatherWind);frame.drawString(info,160,191,2);
   // frame.setTextColor(0xBDF7,0x1025);frame.drawString("Auto-refresh: every 15 min",160,223,1);
  }
  present();
}
// Hybrid Peach: two soft neon eyes with glow, a wandering gaze, smooth colour
// blending between moods, and hearts/smile only when happy. All procedural.
static float eyeShiftX=0,eyeShiftY=0,eyeOpen=1.0f;
static uint32_t nextBlinkAt=0,blinkStartAt=0;
static uint32_t robotFrameAt=0;
static uint16_t blend565(uint16_t a,uint16_t b,float t){
  t=clampf(t,0,1);
  int ar=(a>>11)&31,ag=(a>>5)&63,ab=a&31;
  int br=(b>>11)&31,bg=(b>>5)&63,bb=b&31;
  return ((int)(ar+(br-ar)*t+0.5f)<<11) | ((int)(ag+(bg-ag)*t+0.5f)<<5) | (int)(ab+(bb-ab)*t+0.5f);
}
static void peachHeart(int x,int y,int r,uint16_t c){
  frame.fillSmoothCircle(x-r/2,y-r/3,r/2,c,BLACK);
  frame.fillSmoothCircle(x+r/2,y-r/3,r/2,c,BLACK);
  frame.fillTriangle(x-r,y-r/4,x+r,y-r/4,x,y+r,c);
}
static void robotAutoReact(uint32_t ms){

  if(!lastInteract)lastInteract=ms;

  bool idle=(ms-lastInteract>60000UL);

  if(emotion==EM_SLEEPY && idle){emotionUntil=ms+8000;return;}   // stay asleep while idle

  if(emotion!=EM_NEUTRAL)return;

  if(idle){setEmotion(EM_SLEEPY,8000);return;}

  if(!robotNextAuto){robotNextAuto=ms+random(8000,16000);return;}

  if((int32_t)(ms-robotNextAuto)<0)return;

  robotNextAuto=ms+random(9000,22000);

  bool rainy=weatherValid && weatherCode>=51;

  switch(random(rainy?7:6)){

    case 0:setEmotion(EM_WINK,1000);break;

    case 1:setEmotion(EM_SUSPICIOUS,2600);break;

    case 2:setEmotion(EM_EXCITED,2200);break;

    case 3:setEmotion(EM_BLUSH,2200);break;

    case 4:setEmotion(EM_HAPPY,2000);break;

    case 5:setEmotion(EM_SLEEPY,3500);break;

    default:setEmotion(EM_SAD,3500);break;

  }

}

static void drawSparkle(int x,int y,int s,uint16_t c){

  frame.drawFastHLine(x-s,y,2*s+1,c);frame.drawFastVLine(x,y-s,2*s+1,c);

  frame.drawLine(x-s/2,y-s/2,x+s/2,y+s/2,c);frame.drawLine(x-s/2,y+s/2,x+s/2,y-s/2,c);

}

static void drawSpiral(int cx,int cy,int maxR,uint32_t ms,float dir,uint16_t c){

  float px=cx,py=cy,rot=ms*0.012f*dir;

  for(int i=1;i<=46;i++){

    float t=i/46.0f,a=t*3.0f*PI2*dir+rot,r=t*maxR;

    float nx=cx+cosf(a)*r,ny=cy+sinf(a)*r;

    frame.drawWideLine(px,py,nx,ny,3,c,BLACK);

    px=nx;py=ny;

  }

}

static void drawRobotEyes(){

  uint32_t ms=millis();

  float dt=robotFrameAt?clampf((ms-robotFrameAt)/1000.0f,0.01f,0.12f):0.07f;

  robotFrameAt=ms;

  robotAutoReact(ms);

  frame.fillSprite(BLACK);

  uint8_t em=emotion;

  uint16_t base=tft.color565(96,220,250);

  // Gaze: tilt (strong) + lazy idle wander (weak while tilting)

  static float idleX=0,idleY=0;static uint32_t nextIdle=0;

  if((int32_t)(ms-nextIdle)>=0){idleX=random(-11,12);idleY=random(-7,8);nextIdle=ms+random(1400,4200);}

  float gx=tiltY*EYE_GAIN_X*(EYE_INVERT_X?-1.0f:1.0f);

  float gy=tiltX*EYE_GAIN_Y*(EYE_INVERT_Y?-1.0f:1.0f);

  float idleScale=(fabsf(gx)+fabsf(gy)>8)?0.25f:1.0f;

  float targetX=clampf(gx+idleX*idleScale,-EYE_MAX_X,EYE_MAX_X);

  float targetY=clampf(gy+idleY*idleScale,-EYE_MAX_Y,EYE_MAX_Y);

  if(em==EM_SUSPICIOUS)targetX=((ms/1300)%2)?-EYE_MAX_X:EYE_MAX_X;

  if(em==EM_SLEEPY){targetX*=0.3f;targetY=6;}

  if(em==EM_DIZZY){targetX=sinf(ms*0.018f)*EYE_MAX_X;targetY=cosf(ms*0.014f)*8;}

  float follow=clampf(dt*(em==EM_DIZZY?14.0f:9.0f),0.0f,1.0f);

  eyeShiftX+=(targetX-eyeShiftX)*follow;

  eyeShiftY+=(targetY-eyeShiftY)*follow;

  if(!nextBlinkAt)nextBlinkAt=ms+random(2300,5100);

  if((int32_t)(ms-nextBlinkAt)>=0){blinkStartAt=ms;nextBlinkAt=ms+random(2900,6500);}

  float blink=1.0f;

  if(blinkStartAt && ms-blinkStartAt<220){

    float phase=(ms-blinkStartAt)/220.0f;

    blink=0.07f+0.93f*fabsf(2.0f*phase-1.0f);

  }

  float targetOpen=blink;

  switch(em){

    case EM_HAPPY:case EM_BLUSH:targetOpen=0.13f;break;

    case EM_ANGRY:targetOpen=0.48f;break;

    case EM_STARTLED:targetOpen=1.15f;break;

    case EM_SLEEPY:targetOpen=0.26f+0.05f*sinf(ms*0.0035f);break;

    case EM_SAD:targetOpen=fminf(blink,0.8f);break;

    case EM_WINK:targetOpen=1.0f;break;

    case EM_SUSPICIOUS:targetOpen=0.42f;break;

    case EM_EXCITED:targetOpen=1.1f;break;

    default:break;

  }

  eyeOpen+=(targetOpen-eyeOpen)*clampf(dt*14.0f,0,1);

  uint16_t wanted=base;

  switch(em){

    case EM_ANGRY:wanted=tft.color565(255,65,32);break;

    case EM_HAPPY:wanted=tft.color565(255,133,194);break;

    case EM_BLUSH:wanted=tft.color565(255,160,205);break;

    case EM_LOVE:wanted=tft.color565(255,80,150);break;

    case EM_SAD:wanted=tft.color565(110,150,255);break;

    case EM_SLEEPY:wanted=tft.color565(70,150,180);break;

    case EM_DIZZY:wanted=tft.color565(190,230,90);break;

    case EM_SUSPICIOUS:wanted=tft.color565(255,190,80);break;

    case EM_EXCITED:wanted=tft.color565(255,214,80);break;

    default:break;

  }

  static uint16_t shownColor=0;

  shownColor=shownColor?blend565(shownColor,wanted,clampf(dt*9.0f,0,1)):wanted;

  const uint16_t yellow=0xFFE0;

  const int centers[2]={91,229};

  int baseCy=116+lroundf(eyeShiftY);

  if(em==EM_EXCITED)baseCy-=lroundf(7*fabsf(sinf(ms*0.012f)));   // bouncing

  for(int i=0;i<2;i++){

    int cx=centers[i]+lroundf(eyeShiftX),cy=baseCy;

    int rx=(em==EM_STARTLED)?38:37;

    int ry=max(3,(int)lroundf(47*eyeOpen));

    if(em==EM_WINK && i==1)ry=4;

    uint16_t color=shownColor;

    if(em==EM_LOVE){peachHeart(cx,cy-4,lroundf(30*(1.0f+0.12f*sinf(ms*0.012f))),color);continue;}

    if(em==EM_DIZZY){drawSpiral(cx,cy,38,ms,i?-1.0f:1.0f,color);continue;}

    if(em!=EM_ANGRY){

      frame.fillSmoothRoundRect(cx-rx-7,cy-ry-7,2*rx+14,2*ry+14,min(rx,ry)+7,blend565(color,BLACK,0.86f),BLACK);

      frame.fillSmoothRoundRect(cx-rx-3,cy-ry-3,2*rx+6,2*ry+6,min(rx,ry)+3,blend565(color,BLACK,0.70f),BLACK);

    }

    frame.fillSmoothRoundRect(cx-rx,cy-ry,2*rx,2*ry,min(rx,ry),color,BLACK);

    if(em==EM_ANGRY){

      if(i==0)frame.fillTriangle(cx-rx-2,cy-ry-4,cx+rx+2,cy-ry-4,cx+rx+2,cy-ry+23,BLACK);

      else    frame.fillTriangle(cx-rx-2,cy-ry-4,cx+rx+2,cy-ry-4,cx-rx-2,cy-ry+23,BLACK);

      for(int j=0;j<4;j++){

        int fx=cx-25+j*17;

        int flame=8+(int)((ms/110+j*9+i*5)%13);

        frame.fillTriangle(fx-6,cy-ry+1,fx+6,cy-ry+1,fx,cy-ry-flame,0xFD20);

        frame.fillTriangle(fx-3,cy-ry,fx+3,cy-ry,fx,cy-ry-flame/2,0xFFE0);

      }

    }else if(em==EM_HAPPY||em==EM_BLUSH){

      frame.fillRoundRect(cx-rx+3,cy-ry-3,2*rx-6,max(3,ry),min(rx,ry),BLACK);

      if(em==EM_BLUSH)frame.fillSmoothCircle(cx+(i?24:-24),cy+ry+18,10,tft.color565(255,110,150),BLACK);

    }else if(em==EM_SAD){

      if(i==0)frame.fillTriangle(cx-rx-2,cy-ry-4,cx+rx+2,cy-ry-4,cx-rx-2,cy-ry+26,BLACK);

      else    frame.fillTriangle(cx-rx-2,cy-ry-4,cx+rx+2,cy-ry-4,cx+rx+2,cy-ry+26,BLACK);

      int tx=cx+(i?18:-18),ty=cy+ry-4+(int)((ms/18+i*17)%38);

      uint16_t tear=tft.color565(120,210,255);

      frame.fillSmoothCircle(tx,ty,4,tear,BLACK);frame.fillTriangle(tx-3,ty-1,tx+3,ty-1,tx,ty-9,tear);

    }else if(em==EM_SLEEPY){

      frame.fillRect(cx-rx-2,cy-ry-2,2*rx+4,(ry*9)/10+2,BLACK);   // heavy lid

    }else if(em==EM_SUSPICIOUS){

      frame.drawWideLine(cx-rx,cy-ry-(i?18:10),cx+rx,cy-ry-(i?28:10),5,color,BLACK); // one brow raised

      frame.fillRect(cx-rx-2,cy-ry-1,2*rx+4,(ry*6)/10,BLACK);                          // flat squint lid

    }else if(em==EM_EXCITED){

      drawSparkle(cx-12,cy-ry/3,5+(int)((ms/120+i)%4),WHITE);

      drawSparkle(cx+13,cy+ry/4,3+(int)((ms/150+i*2)%3),WHITE);

    }else if(ry>16){

      frame.fillEllipse(cx-12,cy-ry/3,9,max(5,ry/3),blend565(color,WHITE,0.53f));

    }

  }

  if(em==EM_HAPPY||em==EM_BLUSH){

    uint16_t pink=tft.color565(255,130,188);

    float bob=sinf(ms*.005f);

    peachHeart(160,40+lroundf(3*bob),15,pink);

    peachHeart(39,61-lroundf(3*bob),9,blend565(pink,BLACK,.22f));

    peachHeart(282,63+lroundf(2*bob),9,blend565(pink,BLACK,.22f));

    for(int x=123;x<=197;x+=3){

      float u=(x-160)/37.0f;

      frame.fillSmoothCircle(x,192+lroundf(12*(1-u*u)),3,pink,BLACK);

    }

  }else if(em==EM_LOVE){                       // floating hearts

    for(int k=0;k<5;k++){

      float p=fmodf(ms*0.0006f+k*0.2f,1.0f);

      int x=40+k*60+lroundf(8*sinf(ms*0.004f+k));

      peachHeart(x,215-lroundf(p*190),6+(k%2)*2,blend565(tft.color565(255,100,160),BLACK,p*0.85f));

    }

  }else if(em==EM_SLEEPY){                     // Zzz

    for(int k=0;k<3;k++){

      float p=fmodf(ms*0.00035f+k/3.0f,1.0f);

      frame.setTextDatum(MC_DATUM);frame.setTextColor(blend565(0x7BEF,BLACK,p*0.8f),BLACK);

      frame.drawString(k==2?"Z":"z",250+k*18+lroundf(p*12),64-lroundf(p*44),k==2?4:2);

    }

  }else if(em==EM_DIZZY){                      // orbiting stars

    for(int k=0;k<3;k++){

      float a=ms*0.006f+k*2.09f;

      drawSparkle(160+lroundf(cosf(a)*55),36+lroundf(sinf(a)*10),4,yellow);

    }

  }else if(em==EM_WINK){

    drawSparkle(284,58,7,yellow);

  }else if(em==EM_EXCITED){

    drawSparkle(36,46,4+(int)((ms/140)%3),yellow);

    drawSparkle(286,60,3+(int)((ms/170)%4),yellow);

    drawSparkle(160,30,3+(int)((ms/120)%3),yellow);

  }else if(em==EM_STARTLED){

    frame.setTextDatum(MC_DATUM);frame.setTextColor(yellow,BLACK);

    frame.drawString("!",160,26,4);

  }

  peachDrawPopup(ms);

  present();

}

// Built-in fallback letter, shown only when no letters have been synced yet.
// Use \n for a new line.
static const char MEDIA_DEFAULT_DOCUMENT[] =
  "PEACH Media Hub\n"
  "\n"
  "Add text documents to the GitHub 'letters' folder to synchronize content.\n"
  "\n"
  "End of document.";

// =====================================================================
//  PEACH CLOUD SYNC v3  -  GitHub  ->  SD card mirror
//
//  Repo layout (branch "main"):
//     photos/index.txt    photos/*.bmp     (24-bit BMP, any size up to 1600 px)
//     videos/index.txt    videos/*.mjpeg   (320x240 Motion-JPEG)
//     letters/index.txt   letters/*.txt
//
//  index.txt = one entry per line, in the order you want them shown:
//        beach.bmp
//        sunset.bmp|2          <- optional revision: change 2 -> 3 to force a re-download
//        # lines starting with # are ignored
//
//  The SD card becomes an exact mirror of the index:
//     * file added to index      -> downloaded
//     * file removed from index  -> deleted from SD
//     * revision number changed  -> downloaded again (use it when you REPLACE a photo/video
//                                   but keep the same file name)
//     * letters                  -> always compared with GitHub; edited text is updated
//  An empty index.txt, an unreachable GitHub or a failed download never wipes your SD cache.
//  To remove everything, leave a single "# empty" line in index.txt.
//  Media Hub lock is a local privacy deterrent, not encrypted storage.
// =====================================================================
static const char MEDIA_ACCESS_PIN[]="2222";
static String mediaPinInput="";
static uint8_t mediaPinFailures=0;
static uint32_t mediaPinBlockedUntil=0;
static bool mediaUnlocked=false;
static uint32_t mediaSlideNext=0;
static constexpr uint32_t MEDIA_SLIDE_INTERVAL_MS=15000UL;
static const char *MEDIA_REMOTE_URL="https://raw.githubusercontent.com/dulwandahan/Desk-Bot-/main";
static const char *MEDIA_DIRS[3]={"/media/images","/media/videos","/media/documents"};
static const char *MEDIA_REMOTE[3]={"photos","videos","letters"};
static const char *MEDIA_EXT[3]={".bmp",".mjpeg",".txt"};
static const char *MEDIA_LABEL[3]={"Image Library","Video Player","Document Reader"};
static constexpr int MEDIA_MAX=24;
static String mediaNames[3][MEDIA_MAX];
static uint8_t mediaCounts[3]={0,0,0};
static int mediaIndex[3]={0,0,0};
static String mediaSyncStatus="Tap SYNC to update content";
static bool mediaEverSynced=false;
static uint32_t mediaLastSync=0;
static bool mediaSyncBusy=false, mediaCancel=false;
static uint32_t mediaSyncStart=0;
static int mediaSecKind=0, mediaSecN=0, mediaSecDone=0;
static float mediaFileFrac=0;
static String mediaProgLine="";
// Scratch arrays are static (not on the stack) because HTTPS needs lots of stack.
static String sIdxNames[MEDIA_MAX], sIdxRevs[MEDIA_MAX], sOldNames[MEDIA_MAX], sOldRevs[MEDIA_MAX], sKeepRevs[MEDIA_MAX];
static uint32_t mediaVideoNextFrame=0;
static File mediaVideoFile;
static uint8_t *mediaJpegBuffer=nullptr;
static const size_t MEDIA_JPEG_CAP=24000; // bounds RAM; oversized JPEG frames are skipped

static bool mediaSafeName(const String &s,int kind){
  if(s.length()<5 || s.length()>64 || s[0]=='.')return false;
  for(size_t i=0;i<s.length();i++){
    char c=s[i];
    if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.'))return false;
  }
  String lower=s;lower.toLowerCase();
  return lower.endsWith(MEDIA_EXT[kind]);
}
static String mediaPath(int kind,const String &name){return String(MEDIA_DIRS[kind])+"/"+name;}
static String mediaManifestPath(int kind){return String(MEDIA_DIRS[kind])+"/.rev";}
static void mediaEnsureDirs(){
  if(!sdOK)return;
  if(!SD.exists("/media"))SD.mkdir("/media");
  for(int i=0;i<3;i++)if(!SD.exists(MEDIA_DIRS[i]))SD.mkdir(MEDIA_DIRS[i]);
}
// Validate cached content before showing it or skipping a download.
static bool mediaValidFile(int kind,const String &path){
  if(!sdOK)return false;
  File f=SD.open(path,FILE_READ);
  if(!f || f.isDirectory()){if(f)f.close();return false;}
  size_t size=f.size();
  bool valid=false;
  if(kind==0 && size>=54 && size<=500UL*1024UL){
    // BMP header: 24-bit, uncompressed, sane dimensions and complete pixel data.
    uint16_t magic=bmp16(f);
    (void)bmp32(f);(void)bmp32(f);
    uint32_t offset=bmp32(f),dib=bmp32(f);
    int32_t w=(int32_t)bmp32(f),h=(int32_t)bmp32(f);
    uint16_t planes=bmp16(f),depth=bmp16(f);
    uint32_t compression=bmp32(f);
    int64_t ah=h<0?-(int64_t)h:(int64_t)h;
    uint64_t bytes=(w>0 && ah>0)?(((uint64_t)w*3+3)&~3ULL)*(uint64_t)ah:0;
    valid=magic==0x4D42 && dib>=40 && w>0 && w<=1600 && ah>0 && ah<=1600 &&
          planes==1 && depth==24 && compression==0 && offset>=54 &&
          (uint64_t)offset+bytes<=(uint64_t)size;
  }else if(kind==1){
    valid=size>4 && size<=8UL*1024UL*1024UL;
  }else if(kind==2){
    valid=size>0 && size<=12UL*1024UL;
  }
  f.close();return valid;
}
// The manifest (/media/<kind>/.rev) remembers the display order and the revision of each file.
static int mediaReadManifest(int kind,String *names,String *revs,int cap){
  int n=0;
  File f=SD.open(mediaManifestPath(kind),FILE_READ);
  if(!f)return 0;
  while(f.available() && n<cap){
    String line=f.readStringUntil('\n');line.trim();
    if(!line.length())continue;
    int bar=line.indexOf('|');
    String name=bar>=0?line.substring(0,bar):line;
    String rev=bar>=0?line.substring(bar+1):String("");
    if(!mediaSafeName(name,kind))continue;
    names[n]=name;revs[n]=rev;n++;
  }
  f.close();return n;
}
static void mediaWriteManifest(int kind,String *names,String *revs,int n){
  String path=mediaManifestPath(kind);
  String tmp=path+".new";
  SD.remove(tmp);
  File f=SD.open(tmp,FILE_WRITE);
  if(!f)return;
  bool ok=true;
  for(int i=0;i<n;i++){
    if(f.print(names[i])==0 || f.print('|')==0 || f.println(revs[i])==0){ok=false;break;}
  }
  f.flush();f.close();
  if(!ok){SD.remove(tmp);Serial.println("Media manifest write failed");return;}
  // Preserve the previous manifest until the replacement is fully written.
  String backup=path+".bak";
  SD.remove(backup);
  if(SD.exists(path) && !SD.rename(path,backup)){SD.remove(tmp);return;}
  if(!SD.rename(tmp,path)){
    if(SD.exists(backup))SD.rename(backup,path);
    SD.remove(tmp);Serial.println("Media manifest commit failed");return;
  }
  SD.remove(backup);
}
// Builds the in-RAM library from the SD card: manifest order first, otherwise folder scan.
static void mediaReadLocal(int kind){
  mediaCounts[kind]=0;
  if(!sdOK)return;
  String mn[MEDIA_MAX],mr[MEDIA_MAX];
  int m=mediaReadManifest(kind,mn,mr,MEDIA_MAX);
  if(m>0){
    for(int i=0;i<m;i++)
      if(mediaValidFile(kind,mediaPath(kind,mn[i])))mediaNames[kind][mediaCounts[kind]++]=mn[i];
  }else{
    File dir=SD.open(MEDIA_DIRS[kind]);
    if(dir && dir.isDirectory()){
      File f=dir.openNextFile();
      while(f){
        if(!f.isDirectory()){
          String name=String(f.name());int slash=name.lastIndexOf('/');
          if(slash>=0)name=name.substring(slash+1);
          if(mediaSafeName(name,kind) && mediaCounts[kind]<MEDIA_MAX && f.size()>0)
            mediaNames[kind][mediaCounts[kind]++]=name;
        }
        f.close();f=dir.openNextFile();
      }
    }
    if(dir)dir.close();
    int kept=0;
    for(int i=0;i<mediaCounts[kind];i++){
      if(mediaValidFile(kind,mediaPath(kind,mediaNames[kind][i])))mediaNames[kind][kept++]=mediaNames[kind][i];
      else Serial.printf("Media invalid cache: %s\n",mediaNames[kind][i].c_str());
    }
    mediaCounts[kind]=kept;
    for(int i=0;i<kept;i++)for(int j=i+1;j<kept;j++)
      if(mediaNames[kind][j]<mediaNames[kind][i]){String t=mediaNames[kind][i];mediaNames[kind][i]=mediaNames[kind][j];mediaNames[kind][j]=t;}
  }
  if(mediaIndex[kind]>=mediaCounts[kind])mediaIndex[kind]=0;
}
static void mediaReadAll(){
  for(int k=0;k<3;k++)mediaReadLocal(k);
  if(!mediaEverSynced)
    mediaSyncStatus=String("Saved: ")+mediaCounts[0]+" photos, "+mediaCounts[1]+" videos, "+mediaCounts[2]+" documents";
}
// ---- Sync progress screen ----
static bool mediaLowMemoryDisplay=false;
static void mediaDrawProgress(){
  if(mediaLowMemoryDisplay){
    float frac=((float)mediaSecKind+((float)mediaSecDone+mediaFileFrac)/(float)max(1,mediaSecN))/3.0f;
    frac=clampf(frac,0,1);
    tft.fillScreen(0x1025);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(PEACH,0x1025);tft.drawString("Cloud Sync",160,38,4);
    tft.setTextColor(0xAD97,0x1025);tft.drawString(String(MEDIA_LABEL[mediaSecKind])+"  ("+String(mediaSecKind+1)+"/3)",160,80,2);
    tft.setTextColor(WHITE,0x1025);tft.drawString(mediaProgLine,160,110,1);
    tft.fillRoundRect(40,136,240,12,6,0x2947);
    int bar=lroundf(240*frac);if(bar>=12)tft.fillRoundRect(40,136,bar,12,6,PEACH);
    tft.setTextColor(WHITE,0x1025);tft.drawString(String((int)(frac*100))+"%",160,166,2);
    tft.setTextColor(0xAD97,0x1025);tft.drawString("Touch screen to cancel",160,214,2);
    return;
  }
  float frac=((float)mediaSecKind+((float)mediaSecDone+mediaFileFrac)/(float)max(1,mediaSecN))/3.0f;
  frac=clampf(frac,0,1);
  frame.fillSprite(0x1025);
  centered("Cloud Sync",38,4,PEACH,0x1025);
  centered(String(MEDIA_LABEL[mediaSecKind])+"  ("+String(mediaSecKind+1)+"/3)",80,2,0xAD97,0x1025);
  centeredFit(mediaProgLine,110,WHITE,0x1025);
  frame.fillSmoothRoundRect(40,136,240,12,6,0x2947,0x1025);
  int w=lroundf(240*frac);
  if(w>=12)frame.fillSmoothRoundRect(40,136,w,12,6,PEACH,0x2947);
  centered(String((int)(frac*100))+"%",166,2,WHITE,0x1025);
  centered("Touch screen to cancel",214,2,0xAD97,0x1025);
  frame.pushSprite(0,0);
}
static bool mediaCheckCancel(){
  static uint32_t lastCheck=0;
  uint32_t now=millis();
  if(!mediaCancel && now-mediaSyncStart>800 && now-lastCheck>120){
    lastCheck=now;
    if(touch.touched())mediaCancel=true;
  }
  return mediaCancel;
}
static uint32_t mediaFileHash(const String &path){
  File f=SD.open(path,FILE_READ);
  if(!f)return 0;
  uint32_t h=2166136261UL;uint8_t b[128];int n;
  while((n=f.read(b,sizeof(b)))>0)for(int i=0;i<n;i++)h=(h^b[i])*16777619UL;
  f.close();return h;
}
// The index is fetched with a unique ?t= value so GitHub's CDN cache (about 5 minutes)
// can never hand back an outdated copy.
static int mediaFetchIndex(int kind,String &out){
  out="";
  WiFiClientSecure client;client.setInsecure(); // public content only
  HTTPClient http;http.setTimeout(10000);
  String url=String(MEDIA_REMOTE_URL)+"/"+MEDIA_REMOTE[kind]+"/index.txt?t="+String(millis());
  int code=-1;
  if(http.begin(client,url)){
    code=http.GET();
    if(code==HTTP_CODE_OK){
      int len=http.getSize();
      if(len>6144)code=-2;
      else{
        out=http.getString();
        if(out.length()>6144 || out.length()==0)code=-2;
      }
    }else Serial.printf("Media index GET failed %d (%s): %s\n",code,http.errorToString(code).c_str(),url.c_str());
    http.end();
  }else Serial.printf("Media index begin failed: %s\n",url.c_str());
  client.stop();
  return code;
}
enum {LD_FAIL=0,LD_NEW=1,LD_CHANGED=2,LD_SAME=3};
static int mediaDownloadOnce(const String &url,const String &path,int kind){
  if(!sdOK || WiFi.status()!=WL_CONNECTED)return LD_FAIL;
  WiFiClientSecure client;client.setInsecure();
  HTTPClient http;
  http.setTimeout(12000);http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if(!http.begin(client,url)){Serial.printf("Media HTTP begin failed: %s\n",url.c_str());return LD_FAIL;}
  int code=http.GET();
  if(code!=HTTP_CODE_OK){
    Serial.printf("Media GET failed %d (%s), heap %u, largest %u: %s\n",code,http.errorToString(code).c_str(),
      (unsigned)ESP.getFreeHeap(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),url.c_str());
    http.end();return LD_FAIL;
  }
  int contentLength=http.getSize();
  const int maxBytes=kind==1?8*1024*1024:(kind==0?500*1024:12*1024);
  if(contentLength>maxBytes){http.end();return LD_FAIL;}
  String tmp=path+".part";
  SD.remove(tmp);
  File f=SD.open(tmp,FILE_WRITE);
  if(!f){http.end();return LD_FAIL;}
  WiFiClient *stream=http.getStreamPtr();
  static uint8_t buf[1024];
  int total=0;bool ok=true;
  uint32_t lastData=millis(),lastDraw=0;
  while(http.connected() || stream->available()){
    int n=stream->available();
    if(n>0){
      n=min(n,(int)sizeof(buf));
      int got=stream->readBytes(buf,n);
      if(got<=0 || total+got>maxBytes || f.write(buf,got)!=(size_t)got){ok=false;break;}
      total+=got;lastData=millis();
      if(contentLength>=0 && total>=contentLength)break;
    }else{
      if(millis()-lastData>12000){ok=false;break;}
      delay(1);
    }
    if(contentLength>0 && millis()-lastDraw>350){
      lastDraw=millis();mediaFileFrac=(float)total/(float)contentLength;mediaDrawProgress();
    }
    if(mediaCheckCancel()){ok=false;break;}
  }
  bool connectionEnded=!http.connected() && !stream->available();
  bool stalled=millis()-lastData>12000;
  f.flush();f.close();http.end();
  if(contentLength>=0 && total!=contentLength)ok=false;
  if(!ok)Serial.printf("Media interrupted: received=%d expected=%d disconnected=%d stalled=%d cancelled=%d heap=%u largest=%u\n",
    total,contentLength,(int)connectionEnded,(int)stalled,(int)mediaCancel,
    (unsigned)ESP.getFreeHeap(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  if(total==0)ok=false;
  Serial.printf("Media transfer: %d bytes, expected %d, ok %d, %s\n",total,contentLength,(int)ok,path.c_str());
  if(ok)ok=mediaValidFile(kind,tmp);
  if(!ok){SD.remove(tmp);return LD_FAIL;}
  int result=LD_NEW;
  if(SD.exists(path)){
    // Letters: skip the write entirely when the text is identical.
    if(kind==2 && mediaValidFile(2,path) && mediaFileHash(tmp)==mediaFileHash(path)){SD.remove(tmp);return LD_SAME;}
    result=LD_CHANGED;
    String backup=path+".old";
    SD.remove(backup);
    if(!SD.rename(path,backup)){SD.remove(tmp);return LD_FAIL;}
    if(!SD.rename(tmp,path)){
      SD.rename(backup,path);SD.remove(tmp);
      Serial.printf("Media replace failed, original preserved: %s\n",path.c_str());
      return LD_FAIL;
    }
    SD.remove(backup);
    return result;
  }
  if(!SD.rename(tmp,path)){Serial.printf("Media rename failed: %s\n",path.c_str());SD.remove(tmp);return LD_FAIL;}
  return result;
}
// Retry transient GitHub/TLS interruptions. Each attempt uses a new connection
// and a fresh .part file. The original cached file is NEVER touched on failure.
static int mediaDownload(const String &url,const String &path,int kind){
  for(int attempt=1;attempt<=3 && !mediaCancel;attempt++){
    Serial.printf("Media download attempt %d/3: %s\n",attempt,path.c_str());
    int result=mediaDownloadOnce(url,path,kind);
    if(result!=LD_FAIL)return result;
    if(attempt<3 && !mediaCancel){
      Serial.printf("Media retrying after interrupted download (%d/3)\n",attempt);
      uint32_t until=millis()+1500UL*attempt;
      while((int32_t)(millis()-until)<0 && !mediaCancel)delay(50);
    }
  }
  return LD_FAIL;
}
// Deletes files that are no longer listed in the index (and leftover .part files).
static int mediaRemoveStale(int kind,String *keep,int n){
  int removed=0;
  for(int pass=0;pass<4;pass++){
    String doomed[8];int d=0;
    File dir=SD.open(MEDIA_DIRS[kind]);
    if(!dir || !dir.isDirectory()){if(dir)dir.close();return removed;}
    File f=dir.openNextFile();
    while(f && d<8){
      if(!f.isDirectory()){
        String name=String(f.name());int sl=name.lastIndexOf('/');
        if(sl>=0)name=name.substring(sl+1);
        bool part=name.endsWith(".part");
        bool known=false;
        for(int i=0;i<n;i++)if(keep[i]==name)known=true;
        if(!known && (part || mediaSafeName(name,kind)))doomed[d++]=name;
      }
      f.close();f=dir.openNextFile();
    }
    if(f)f.close();
    dir.close();
    if(!d)break;
    for(int i=0;i<d;i++){
      if(SD.remove(mediaPath(kind,doomed[i]))){removed++;Serial.printf("Media removed: %s\n",doomed[i].c_str());}
    }
  }
  return removed;
}
static void mediaSyncSection(int kind,int &nAdd,int &nUpd,int &nDel,int &nFail,bool &gotIndex){
  gotIndex=false;
  mediaProgLine=String("Checking ")+MEDIA_LABEL[kind]+"...";
  mediaDrawProgress();
  String index;
  int code=mediaFetchIndex(kind,index);
  if(code!=HTTP_CODE_OK){Serial.printf("Media %s: index unavailable (%d), cache kept\n",MEDIA_LABEL[kind],code);return;}
  gotIndex=true;
  // 1) parse index.txt -> names + optional revisions (order is kept)
  int n=0,start=0;
  while(start<(int)index.length() && n<MEDIA_MAX){
    int end=index.indexOf('\n',start);if(end<0)end=index.length();
    String line=index.substring(start,end);line.trim();start=end+1;
    if(!line.length() || line[0]=='#')continue;
    int bar=line.indexOf('|');
    String name=bar>=0?line.substring(0,bar):line;
    String rev=bar>=0?line.substring(bar+1):String("");
    name.trim();rev.trim();
    for(size_t i=0;i<rev.length();i++){
      char c=rev[i];
      if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.'))rev.setCharAt(i,'_');
    }
    if(rev.length()>16)rev=rev.substring(0,16);
    if(!mediaSafeName(name,kind))continue;
    bool dup=false;for(int i=0;i<n;i++)if(sIdxNames[i]==name)dup=true;
    if(dup)continue;
    sIdxNames[n]=name;sIdxRevs[n]=rev;n++;
  }
  // 2) previous revisions
  int oldCount=mediaReadManifest(kind,sOldNames,sOldRevs,MEDIA_MAX);
  for(int i=0;i<n;i++){
    sKeepRevs[i]="";
    for(int j=0;j<oldCount;j++)if(sOldNames[j]==sIdxNames[i])sKeepRevs[i]=sOldRevs[j];
  }
  // 3) download what is new / changed
  int failedBefore=nFail;
  mediaSecN=n;
  for(int i=0;i<n && !mediaCancel;i++){
    mediaSecDone=i;mediaFileFrac=0;
    String path=mediaPath(kind,sIdxNames[i]);
    bool valid=mediaValidFile(kind,path);
    bool revChanged=sIdxRevs[i].length() && sIdxRevs[i]!=sKeepRevs[i];
    if(valid && kind!=2 && !revChanged)continue;
    String q=(kind!=2 && sIdxRevs[i].length())?sIdxRevs[i]:String(millis()); // cache-buster
    mediaProgLine=String(kind==0?"Photo: ":(kind==1?"Video: ":"Doc: "))+sIdxNames[i];
    mediaDrawProgress();
    int res=mediaDownload(String(MEDIA_REMOTE_URL)+"/"+MEDIA_REMOTE[kind]+"/"+sIdxNames[i]+"?v="+q,path,kind);
    if(res==LD_FAIL){if(!mediaCancel)nFail++;}
    else{
      sKeepRevs[i]=sIdxRevs[i];
      if(res==LD_NEW)nAdd++;else if(res==LD_CHANGED)nUpd++;
    }
    delay(30);
  }
  mediaSecDone=n;mediaFileFrac=0;
  // 4) mirror deletions: anything not in the index is removed from the SD card
  if(!mediaCancel && nFail==failedBefore){
    nDel+=mediaRemoveStale(kind,sIdxNames,n);
  }else{
    Serial.printf("Media %s: incomplete sync, stale files preserved\n",MEDIA_LABEL[kind]);
  }
  // 5) save order + revisions of the files that really exist
  int w=0;
  for(int i=0;i<n;i++){
    if(mediaValidFile(kind,mediaPath(kind,sIdxNames[i]))){sOldNames[w]=sIdxNames[i];sOldRevs[w]=sKeepRevs[i];w++;}
  }
  if(!mediaCancel && nFail==failedBefore)mediaWriteManifest(kind,sOldNames,sOldRevs,w);
  else Serial.printf("Media %s: manifest retained for safe retry\n",MEDIA_LABEL[kind]);
  for(int i=0;i<MEDIA_MAX;i++){sIdxNames[i]="";sIdxRevs[i]="";sOldNames[i]="";sOldRevs[i]="";sKeepRevs[i]="";}
  Serial.printf("Media %s sync: listed=%d new=%d changed=%d removed=%d failed=%d\n",MEDIA_LABEL[kind],n,nAdd,nUpd,nDel,nFail);
}
static void mediaStopVideo(){
  if(mediaVideoFile)mediaVideoFile.close();
  if(mediaJpegBuffer){free(mediaJpegBuffer);mediaJpegBuffer=nullptr;} // free RAM for HTTPS
}
// Full sync of photos, videos and letters, with progress screen. Blocking, cancellable by touch.
static void mediaSyncAll(){
  if(mediaSyncBusy)return;
  if(!sdOK){mediaSyncStatus="SD card unavailable";return;}
  if(WiFi.status()!=WL_CONNECTED){mediaSyncStatus="Offline - showing saved files";return;}
  uint32_t waitStart=millis();
  while((weatherBusy||newsBusy) && millis()-waitStart<8000)delay(50);
  if(weatherBusy||newsBusy){mediaSyncStatus="Busy - tap SYNC again";return;}
  size_t largest=heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  if(largest<30000){
    mediaSyncStatus="Low memory - tap SYNC again";
    Serial.printf("Media sync deferred: largest heap block %u\n",(unsigned)largest);
    return;
  }
  mediaSyncBusy=true;mediaCancel=false;mediaSyncStart=millis();
  mediaStopVideo();
  // The 320x240 8-bit sprite occupies 76,800 bytes. HTTPS/TLS needs this
  // contiguous RAM much more than the sync screen does. Draw progress directly
  // to the TFT while syncing, then restore the sprite before returning.
  frame.deleteSprite();
  mediaLowMemoryDisplay=true;
  Serial.printf("Media TLS memory: sprite released, free=%u largest=%u\n",
    (unsigned)ESP.getFreeHeap(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  mediaEnsureDirs();
  int nAdd=0,nUpd=0,nDel=0,nFail=0,okSections=0;
  for(int kind=0;kind<3 && !mediaCancel;kind++){
    mediaSecKind=kind;mediaSecN=0;mediaSecDone=0;mediaFileFrac=0;
    bool got=false;
    mediaSyncSection(kind,nAdd,nUpd,nDel,nFail,got);
    if(got)okSections++;
  }
  mediaReadAll();
  mediaLowMemoryDisplay=false;
  frame.setColorDepth(USE_16BIT_SPRITE?16:8);
  spriteOK=frame.createSprite(W,H)!=nullptr;
  if(!spriteOK){
    Serial.println("FATAL: sprite restore failed after Media sync; rebooting safely");
    delay(200);ESP.restart();
  }
  Serial.printf("Media TLS memory: sprite restored, free=%u largest=%u\n",
    (unsigned)ESP.getFreeHeap(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  mediaSyncBusy=false;
  if(mediaCancel)mediaSyncStatus="Sync cancelled";
  else if(!okSections)mediaSyncStatus="GitHub unreachable - saved files kept";
  else{
    mediaEverSynced=true;
    if(okSections==3 && nFail==0)mediaLastSync=millis();
    DateTime n=nowTime();char tm[8];snprintf(tm,sizeof(tm),"%02d:%02d",n.hour(),n.minute());
    String extra="";
    if(nAdd)extra+=String(nAdd)+" new";
    if(nUpd){if(extra.length())extra+=", ";extra+=String(nUpd)+" updated";}
    if(nDel){if(extra.length())extra+=", ";extra+=String(nDel)+" removed";}
    if(nFail){if(extra.length())extra+=", ";extra+=String(nFail)+" failed";}
    mediaSyncStatus=String("Synced ")+tm+" - "+(extra.length()?extra:String("up to date"));
    if(okSections<3)mediaSyncStatus+=" (partial)";
  }
  Serial.printf("Media sync done: %s | free=%u largest=%u\n",mediaSyncStatus.c_str(),(unsigned)ESP.getFreeHeap(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}
// ---- Text helpers for letters ----
// The built-in fonts are ASCII only: convert curly quotes, dashes, hearts; drop emoji.
static String mediaAscii(const String &in){
  String out;out.reserve(in.length());
  size_t i=0,n=in.length();
  while(i<n){
    uint8_t c=(uint8_t)in[i];
    if(c<0x80){out+=(char)c;i++;continue;}
    int len=(c>=0xF0)?4:((c>=0xE0)?3:((c>=0xC0)?2:1));
    uint32_t cp=(len==2)?(c&0x1F):((len==3)?(c&0x0F):((len==4)?(c&0x07):0));
    for(int k=1;k<len && i+k<n;k++)cp=(cp<<6)|((uint8_t)in[i+k]&0x3F);
    i+=len;
    switch(cp){
      case 0x2018:case 0x2019:out+='\'';break;
      case 0x201C:case 0x201D:out+='"';break;
      case 0x2013:case 0x2014:out+='-';break;
      case 0x2026:out+="...";break;
      case 0x2665:case 0x2764:out+="<3";break;
      case 0xA0:out+=' ';break;
      default:break;
    }
  }
  return out;
}
static String mediaLetterWrapped;
static int mediaLetterLines=0, mediaLetterTop=0;
static String mediaLetterTitle="Document";
static constexpr int LETTER_VISIBLE=7;
// Loads the selected letter and word-wraps it once (not on every redraw).
static void mediaLoadLetter(){
  String raw;
  mediaLetterTitle="Document Reader";
  if(mediaCounts[2]>0){
    String name=mediaNames[2][mediaIndex[2]];
    File f=SD.open(mediaPath(2,name),FILE_READ);
    if(f){raw=f.readString();f.close();}
    String t=name;if(t.length()>4)t.remove(t.length()-4);
    t.replace('_',' ');
    mediaLetterTitle=t;
  }else raw=String(MEDIA_DEFAULT_DOCUMENT);
  if(raw.length()>12000)raw.remove(12000);
  raw=mediaAscii(raw);raw.trim();
  mediaLetterWrapped="";mediaLetterWrapped.reserve(raw.length()+raw.length()/16+32);
  mediaLetterLines=0;mediaLetterTop=0;
  const int maxW=292;
  int pos=0,len=raw.length();
  while(pos<=len && mediaLetterLines<600){
    int nl=raw.indexOf('\n',pos);if(nl<0)nl=len;
    String para=raw.substring(pos,nl);para.replace("\r","");
    pos=nl+1;
    if(!para.length()){mediaLetterWrapped+="\n";mediaLetterLines++;}
    else{
      String line="";int p=0;
      while(p<(int)para.length()){
        int sp=para.indexOf(' ',p);if(sp<0)sp=para.length();
        String word=para.substring(p,sp);p=sp+1;
        if(!word.length())continue;
        String cand=line.length()?(line+" "+word):word;
        if(frame.textWidth(cand,2)<=maxW){line=cand;}
        else{
          if(line.length()){mediaLetterWrapped+=line+"\n";mediaLetterLines++;}
          while(word.length()>1 && frame.textWidth(word,2)>maxW){ // very long word: hard split
            int cut=word.length();
            while(cut>1 && frame.textWidth(word.substring(0,cut),2)>maxW)cut--;
            mediaLetterWrapped+=word.substring(0,cut)+"\n";mediaLetterLines++;
            word=word.substring(cut);
          }
          line=word;
        }
      }
      if(line.length()){mediaLetterWrapped+=line+"\n";mediaLetterLines++;}
    }
  }
}
// ---- Media menu ----
static void drawMediaMenu(){
  appHeader("Media Hub");
  bool online=WiFi.status()==WL_CONNECTED;
  uint16_t sc=online?0x05A9:0x4A49;
  frame.fillSmoothRoundRect(232,5,80,26,13,sc,0x18A6);
  frame.setTextDatum(MC_DATUM);frame.setTextColor(WHITE,sc);
  frame.drawString("SYNC",272,19,2);
  const uint16_t colors[4]={0xB1D2,0x595F,0xD30F,0x2B9F};
  const char *names[4]={"IMAGES","VIDEOS","DOCS","SLIDES"};
  for(int i=0;i<4;i++){
    int x=8+(i%2)*156,y=46+(i/2)*82,w=148,h=76;
    uint16_t c=colors[i];
    frame.fillSmoothRoundRect(x,y,w,h,10,c,0x1025);
    frame.drawFastHLine(x+10,y+1,w-20,blend565(c,WHITE,0.28f));
    int ix=x+36,iy=y+38;
    if(i==0){ // framed picture with sun + mountains
      frame.drawRoundRect(ix-17,iy-13,34,26,4,WHITE);
      frame.fillSmoothCircle(ix+7,iy-5,3,WHITE,c);
      frame.fillTriangle(ix-14,iy+10,ix-5,iy-2,ix+4,iy+10,WHITE);
      frame.fillTriangle(ix-2,iy+10,ix+7,iy+1,ix+14,iy+10,WHITE);
    }else if(i==1){ // play button
      frame.fillSmoothRoundRect(ix-17,iy-13,34,26,5,WHITE,c);
      frame.fillTriangle(ix-5,iy-7,ix-5,iy+7,ix+8,iy,c);
    }else if(i==2){ // envelope
      frame.fillRect(ix-17,iy-12,34,24,WHITE);
      frame.drawLine(ix-17,iy-12,ix,iy+3,c);
      frame.drawLine(ix+17,iy-12,ix,iy+3,c);
    }else{ // stacked frames with play triangle
      frame.drawRoundRect(ix-17,iy-14,30,22,4,WHITE);
      frame.fillSmoothRoundRect(ix-9,iy-6,30,22,4,WHITE,c);
      frame.fillTriangle(ix+1,iy-1,ix+1,iy+11,ix+12,iy+5,c);
    }
    frame.setTextDatum(ML_DATUM);frame.setTextColor(WHITE,c);
    frame.drawString(names[i],x+68,y+28,2);
    int count=(i==3)?mediaCounts[0]:mediaCounts[i];
    frame.drawString(String(count)+(i==3?" photos":" saved"),x+68,y+50,2);
  }
  centeredFit(mediaSyncStatus,215,0xAD97,0x1025);
  centered("Tap SYNC to update content",235,1,0x8C92,0x1025);
  present();
}
static void mediaLock(){
  mediaStopVideo();mediaUnlocked=false;mediaPinInput="";
}
static void mediaBackToMenu(){
  peachLoading("Returning to Media Hub");
  mediaStopVideo();slideDir=0;screenMode=SCREEN_MEDIA;drawMediaMenu();
}
// ---- PIN screen ----
static void mediaDrawPin(){
  frame.fillSprite(0x1025);
  centered("RESTRICTED ACCESS",35,4,PEACH,0x1025);
  centered("Enter 4-digit PIN",69,2,WHITE,0x1025);
  uint32_t now=millis();
  bool blocked=(int32_t)(mediaPinBlockedUntil-now)>0;
  if(blocked){
    centered("Try again in "+String((mediaPinBlockedUntil-now+999)/1000)+"s",100,2,ROSE,0x1025);
  }else{
    String dots="";
    for(int i=0;i<4;i++)dots+=i<(int)mediaPinInput.length()?"* ":"_ ";
    centered(dots,99,4,WHITE,0x1025);
  }
  for(int i=0;i<12;i++){
    int col=i%3,row=i/3,x=34+col*88,y=122+row*27;
    uint16_t color=0x2947;
    frame.fillRoundRect(x,y,77,25,5,color);
    frame.setTextDatum(MC_DATUM);frame.setTextColor(WHITE,color);
    String key=i==9?"BACK":i==10?"0":i==11?"OK":String(i+1);
    frame.drawString(key,x+38,y+12,2);
  }
  frame.setTextDatum(TL_DATUM);frame.setTextColor(WHITE,0x1025);
  frame.drawString("< Back",8,7,2);
  present();
}
static void mediaPinKey(int x,int y){
  if(y<34 && x<65){mediaLock();openMenu();return;}
  if(y<122 || y>=230 || x<34 || x>=287)return;
  int col=(x-34)/88,row=(y-122)/27;
  if(col>2 || row>3 || x>=34+col*88+77 || y>=122+row*27+25)return;
  if((int32_t)(mediaPinBlockedUntil-millis())>0){mediaDrawPin();return;}
  int key=row*3+col;
  if(key==9){if(mediaPinInput.length())mediaPinInput.remove(mediaPinInput.length()-1);}
  else if(key==11){
    if(mediaPinInput==MEDIA_ACCESS_PIN){
      mediaUnlocked=true;mediaPinFailures=0;mediaPinInput="";
      screenMode=SCREEN_MEDIA;
      // Pull the newest content right after unlocking (at most every 10 minutes).
      if(sdOK && WiFi.status()==WL_CONNECTED && (!mediaEverSynced || millis()-mediaLastSync>600000UL))mediaSyncAll();
      slideDir=1;drawMediaMenu();return;
    }
    mediaPinInput="";
    if(++mediaPinFailures>=5){mediaPinFailures=0;mediaPinBlockedUntil=millis()+30000UL;}
  }else if(mediaPinInput.length()<4)mediaPinInput+=String(key==10?0:key+1);
  mediaDrawPin();
}
// ---- Videos (Motion-JPEG, drawn straight to the TFT) ----
static bool mediaJpegCallback(int16_t x,int16_t y,uint16_t w,uint16_t h,uint16_t *bitmap){
  if(y>=240 || x>=320)return false;
  tft.pushImage(x,y,w,h,bitmap); // TFT_eSPI clips partial blocks itself
  return true;
}
static void mediaOpenVideo(){
  mediaStopVideo();
  if(mediaCounts[1]>0)mediaVideoFile=SD.open(mediaPath(1,mediaNames[1][mediaIndex[1]]),FILE_READ);
  mediaVideoNextFrame=0;
}
// Reads the next JPEG (SOI FFD8 ... EOI FFD9) from the file in 512-byte blocks.
static bool mediaReadMjpegFrame(size_t &outLen){
  static uint8_t chunk[512];
  size_t len=0;bool started=false;int previous=-1;
  while(true){
    uint32_t pos=mediaVideoFile.position();
    int n=mediaVideoFile.read(chunk,sizeof(chunk));
    if(n<=0)return false;
    for(int i=0;i<n;i++){
      uint8_t b=chunk[i];
      if(!started){
        if(previous==0xFF && b==0xD8){started=true;mediaJpegBuffer[0]=0xFF;mediaJpegBuffer[1]=0xD8;len=2;}
      }else{
        if(len>=MEDIA_JPEG_CAP){started=false;len=0;previous=-1;continue;} // oversized: resync
        mediaJpegBuffer[len++]=b;
        if(previous==0xFF && b==0xD9){
          mediaVideoFile.seek(pos+i+1); // continue right after this frame next time
          outLen=len;return true;
        }
      }
      previous=b;
    }
  }
}
static void tftPill(int x,int y,int w,int h,const String &label){
  tft.fillRoundRect(x,y,w,h,h/2,0x1025);
  tft.setTextDatum(MC_DATUM);tft.setTextColor(WHITE,0x1025);
  tft.drawString(label,x+w/2,y+h/2+1,2);
}
static void mediaVideoOverlay(){
  tftPill(6,5,74,26,"< Back");
  String c=String(mediaCounts[1]?mediaIndex[1]+1:0)+" / "+String(mediaCounts[1]);
  int w=tft.textWidth(c,2)+24;
  tftPill(314-w,5,w,26,c);
  tftPill(6,207,92,28,"< PREV");
  tftPill(222,207,92,28,"NEXT >");
}
static void mediaVideoTick(){
  if(screenMode!=SCREEN_MEDIA_VIDEOS || !mediaVideoFile || mediaSyncBusy)return;
  uint32_t now=millis();if((int32_t)(now-mediaVideoNextFrame)<0)return;
  mediaVideoNextFrame=now+125; // 8 FPS
  if(!mediaJpegBuffer)mediaJpegBuffer=(uint8_t*)malloc(MEDIA_JPEG_CAP);
  if(!mediaJpegBuffer)return;
  size_t len=0;
  if(mediaReadMjpegFrame(len)){
    bool oldSwap=tft.getSwapBytes();
    tft.setSwapBytes(true); // TJpgDec delivers native-endian RGB565
    TJpgDec.drawJpg(0,0,mediaJpegBuffer,len);
    tft.setSwapBytes(oldSwap);
    mediaVideoOverlay();
  }else mediaVideoFile.seek(0); // end of file: loop
}
// ---- Photo / video viewer ----
static void mediaDrawViewer(){
  int kind=screenMode==SCREEN_MEDIA_IMAGES?0:1;
  char cnt[16];snprintf(cnt,sizeof(cnt),"%d / %d",mediaCounts[kind]?mediaIndex[kind]+1:0,mediaCounts[kind]);
  if(kind==0){
    peachLoading("Loading image...");
    bool ok=mediaCounts[0]>0 && peachPhotoToTFT(mediaPath(0,mediaNames[0][mediaIndex[0]]).c_str());
    if(!ok){
      tft.fillScreen(0x1025);tft.setTextDatum(MC_DATUM);tft.setTextColor(WHITE,0x1025);
      tft.drawString(mediaCounts[0]?"Cannot open this photo":"No saved photos",160,110,2);
    }
    peachTftPhotoOverlay(cnt,"SYNC",mediaCounts[0]>1);
    slideDir=0;
  }else{
    frame.fillSprite(0x1025);
    centered("Video Player",70,4,PEACH,0x1025);
    if(!mediaCounts[1])centered("No saved videos",122,2,WHITE,0x1025);
    else centered(mediaNames[1][mediaIndex[1]],122,2,WHITE,0x1025);
    pillSprite(6,5,74,26,"< Back");
    int w=frame.textWidth(cnt,2)+24;
    pillSprite(314-w,5,w,26,cnt);
    if(mediaCounts[1]>1){pillSprite(6,207,92,28,"< PREV");pillSprite(222,207,92,28,"NEXT >");}
    present();
  }
}
static void mediaViewerStep(int kind,int dir){
  if(mediaCounts[kind]<=0)return;
  mediaIndex[kind]=(mediaIndex[kind]+mediaCounts[kind]+dir)%mediaCounts[kind];
  slideDir=0;
  if(kind==1)mediaOpenVideo();
  drawApp();
}
// ---- Slideshow with a truly translucent analog clock ----
static int mediaClockMinute=-1;
static void mediaDrawMiniClock(){
  DateTime dt=nowTime();
  const int cx=278,cy=46,r=30;
  const uint16_t rim=0xF7DE, ink=0xFFFF, accent=0xF38F;
  // Real glass: darken the photo beneath the dial instead of covering it.
  for(int yy=-r;yy<=r;yy++){
    int xxMax=(int)sqrtf((float)(r*r-yy*yy));
    for(int xx=-xxMax;xx<=xxMax;xx++){
      int px=cx+xx,py=cy+yy;
      if(px<0||px>=W||py<0||py>=H)continue;
      frame.drawPixel(px,py,darken565(frame.readPixel(px,py),105));
    }
  }
  frame.drawCircle(cx,cy,r,rim);
  frame.drawCircle(cx,cy,r-1,0xBDF7);
  for(int k=0;k<12;k++){
    float a=k*PI2/12-PI2/4;
    int inner=k%3==0?r-9:r-6;
    frame.drawLine(cx+lroundf(cosf(a)*inner),cy+lroundf(sinf(a)*inner),
                   cx+lroundf(cosf(a)*(r-3)),cy+lroundf(sinf(a)*(r-3)),ink);
  }
  float hourA=((dt.hour()%12)+dt.minute()/60.0f)*PI2/12-PI2/4;
  float minA=dt.minute()*PI2/60-PI2/4;
  frame.drawWideLine(cx,cy,cx+cosf(hourA)*15,cy+sinf(hourA)*15,4,ink);
  frame.drawWideLine(cx,cy,cx+cosf(minA)*22,cy+sinf(minA)*22,3,ink);
  frame.fillSmoothCircle(cx,cy,3,accent);
  mediaClockMinute=dt.minute();
}
static void mediaDrawSlideshow(){
  bool ok=mediaCounts[0]>0 && peachPhotoToTFT(mediaPath(0,mediaNames[0][mediaIndex[0]]).c_str());
  if(!ok){
    tft.fillScreen(0x1025);tft.setTextDatum(MC_DATUM);tft.setTextColor(WHITE,0x1025);
    tft.drawString(mediaCounts[0]?"Cannot decode photo":"No saved photos",160,110,2);
  }
  peachTftPill(6,5,74,26,"< Back");
  String c=String(mediaCounts[0]?mediaIndex[0]+1:0)+" / "+String(mediaCounts[0]);
  peachTftPill(96,5,tft.textWidth(c,2)+24,26,c);
  // Direct-TFT clock avoids reading an 8-bit sprite's incorrect photo pixels.
  DateTime dt=nowTime();const int cx=278,cy=49,r=29;
  tft.fillCircle(cx,cy,r,0x18C5);tft.drawCircle(cx,cy,r,WHITE);
  for(int k=0;k<12;k++){
    float a=k*PI2/12-PI2/4;
    tft.drawLine(cx+lroundf(cosf(a)*23),cy+lroundf(sinf(a)*23),cx+lroundf(cosf(a)*26),cy+lroundf(sinf(a)*26),WHITE);
  }
  float ha=((dt.hour()%12)+dt.minute()/60.0f)*PI2/12-PI2/4;
  float ma=dt.minute()*PI2/60-PI2/4;
  tft.drawLine(cx,cy,cx+lroundf(cosf(ha)*15),cy+lroundf(sinf(ha)*15),WHITE);
  tft.drawLine(cx,cy,cx+lroundf(cosf(ma)*22),cy+lroundf(sinf(ma)*22),WHITE);
  tft.fillCircle(cx,cy,3,PEACH);
  mediaClockMinute=dt.minute();slideDir=0;
}
static void mediaSlideshowTick(){
  if(screenMode!=SCREEN_MEDIA_SLIDESHOW)return;
  uint32_t now=millis();
  if(mediaCounts[0]>1 && (int32_t)(now-mediaSlideNext)>=0){
    mediaIndex[0]=(mediaIndex[0]+1)%mediaCounts[0];
    mediaSlideNext=now+MEDIA_SLIDE_INTERVAL_MS;
    slideDir=0;mediaDrawSlideshow();
    return;
  }
  static uint32_t lastCheck=0;
  if(now-lastCheck>1000){
    lastCheck=now;
    if(nowTime().minute()!=mediaClockMinute)mediaDrawSlideshow(); // new minute: refresh the clock
  }
}
static void mediaEnterSlideshow(){
  peachLoading("Opening slideshow");
  mediaIndex[0]=0;screenMode=SCREEN_MEDIA_SLIDESHOW;slideDir=0;
  mediaSlideNext=millis()+MEDIA_SLIDE_INTERVAL_MS;
  mediaDrawSlideshow();
}
static void mediaEnter(int kind){
  Serial.printf("MEDIA viewer kind=%d free=%u largest=%u\n",kind,(unsigned)ESP.getFreeHeap(),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  if(kind!=1)mediaStopVideo();
  mediaIndex[kind]=0;photoUiHidden=false;
  screenMode=kind==0?SCREEN_MEDIA_IMAGES:(kind==1?SCREEN_MEDIA_VIDEOS:SCREEN_MEDIA_DOCUMENT);
  slideDir=0;
  if(kind==1)mediaOpenVideo();
  if(kind==2)mediaLoadLetter();
  drawApp();
}
// ---- Letter reader: word-wrapped, scrollable, several letters ----
static void drawMediaDocument(){
  String title=mediaLetterTitle;if(title.length()>22)title=title.substring(0,21)+"...";
  appHeader(title.c_str());
  char cnt[16];snprintf(cnt,sizeof(cnt),"%d / %d",mediaCounts[2]?mediaIndex[2]+1:1,mediaCounts[2]?mediaCounts[2]:1);
  frame.setTextDatum(MR_DATUM);frame.setTextColor(PEACH,0x18A6);frame.drawString(cnt,312,19,2);
  int start=0;
  for(int i=0;i<mediaLetterTop;i++){int e=mediaLetterWrapped.indexOf('\n',start);if(e<0)break;start=e+1;}
  frame.setTextDatum(TL_DATUM);frame.setTextColor(0xF79E,0x1025);
  for(int row=0;row<LETTER_VISIBLE;row++){
    int e=mediaLetterWrapped.indexOf('\n',start);if(e<0)break;
    frame.drawString(mediaLetterWrapped.substring(start,e),14,44+row*22,2);
    start=e+1;
  }
  int maxTop=max(0,mediaLetterLines-LETTER_VISIBLE);
  if(maxTop>0){ // scroll indicator
    int th=max(16,154*LETTER_VISIBLE/mediaLetterLines);
    int ty=42+(154-th)*mediaLetterTop/maxTop;
    frame.fillRect(314,42,3,154,0x2947);
    frame.fillRect(314,ty,3,th,PEACH);
  }
  const char *labels[4]={"< PREV","UP","DOWN","NEXT >"};
  for(int i=0;i<4;i++){
    bool enabled=(i==1)?(mediaLetterTop>0):((i==2)?(mediaLetterTop<maxTop):(mediaCounts[2]>1));
    uint16_t col=enabled?0x2947:0x18A6;
    frame.fillSmoothRoundRect(4+i*79,204,75,30,15,col,0x1025);
    frame.setTextDatum(MC_DATUM);frame.setTextColor(enabled?WHITE:0x6B6D,col);
    frame.drawString(labels[i],4+i*79+37,220,2);
  }
  present();
}
static void mediaLetterStep(int dir){
  if(mediaCounts[2]<=1)return;
  mediaIndex[2]=(mediaIndex[2]+mediaCounts[2]+dir)%mediaCounts[2];
  mediaLoadLetter();slideDir=dir>0?1:-1;drawApp();
}
static void mediaLetterScroll(int lines){
  int maxTop=max(0,mediaLetterLines-LETTER_VISIBLE);
  int nt=constrain(mediaLetterTop+lines,0,maxTop);
  if(nt!=mediaLetterTop){mediaLetterTop=nt;drawApp();}
}

// ---- Peach Arcade: replaces Tilt Ball and Trap Run ----
// Integrated Peach Arcade (single-sketch version)

enum : uint8_t { G_HUB=0, G_MAZE=1, G_CATCH=2, G_JUMP=3, G_SAYS=4 };
enum : uint8_t { GS_READY=0, GS_PLAY=1, GS_OVER=2, GS_PAUSE=3 };

static uint8_t  gGame=G_HUB, gState=GS_READY;
static uint32_t gLastMs=0, gStateAt=0;
static int      gScore=0;
static bool     gNewBest=false;
static uint16_t gBest[4]={0,0,0,0};
static const char *const G_NAMES[4]={"Marble Maze","Heart Catcher","Peach Hop","Peach Says"};
static const char *const G_KEYS[4]={"bestMaze","bestCatch","bestHop","bestSays"};
static const char *const G_HINT[4]={"Tilt to roll to the goal","Tilt to move the basket","Tilt to steer & climb","Watch, then repeat it"};
static const uint16_t G_COL[4]={0x2B9F,0xC9B2,0x05A9,0xF3A0};
static constexpr uint16_t G_BG=0x1025;

// Same axes as the original game: left/right = tiltY, up/down = tiltX.
static inline float gTiltH(){return tiltY*(GAME_INVERT_X?-1.0f:1.0f);}
static inline float gTiltV(){return tiltX*(GAME_INVERT_Y?-1.0f:1.0f);}

// ---------- tiny particle system (shared) ----------
struct GPart{float x,y,vx,vy,life;uint16_t c;};
static GPart gParts[28];
static void gBurst(float x,float y,uint16_t c,int n){
  for(int i=0;i<28 && n>0;i++){
    if(gParts[i].life>0)continue;
    float a=random(0,628)/100.0f,s=(float)random(30,130);
    gParts[i].x=x;gParts[i].y=y;gParts[i].vx=cosf(a)*s;gParts[i].vy=sinf(a)*s-30;
    gParts[i].life=0.35f+random(0,25)/100.0f;gParts[i].c=c;n--;
  }
}
static void gPartsStep(float dt){
  for(int i=0;i<28;i++){
    if(gParts[i].life<=0)continue;
    gParts[i].life-=dt;
    gParts[i].x+=gParts[i].vx*dt;gParts[i].y+=gParts[i].vy*dt;gParts[i].vy+=300*dt;
  }
}
static void gPartsDraw(){
  for(int i=0;i<28;i++)
    if(gParts[i].life>0)frame.fillCircle((int)gParts[i].x,(int)gParts[i].y,gParts[i].life>0.2f?2:1,gParts[i].c);
}

// ---------- shared drawing helpers ----------
static void gBar(const char *title,const char *right){
  frame.fillRect(0,0,320,36,0x18A6);
  frame.drawFastHLine(0,36,320,PEACH);
  frame.setTextDatum(TL_DATUM);frame.setTextColor(WHITE,0x18A6);
  frame.drawString("<",12,8,4);frame.drawString(title,46,10,2);
  if(right && right[0]){
    frame.setTextDatum(MR_DATUM);frame.setTextColor(PEACH,0x18A6);
    frame.drawString(right,312,19,2);
  }
}
static void gHeart(int x,int y,int r,uint16_t c,uint16_t bg){
  frame.fillSmoothCircle(x-r/2,y-r/3,r/2+1,c,bg);
  frame.fillSmoothCircle(x+r/2,y-r/3,r/2+1,c,bg);
  frame.fillTriangle(x-r,y-r/6,x+r,y-r/6,x,y+r,c);
}
static void gOverlay(const char *title,const char *l1,const char *l2){
  frame.fillSmoothRoundRect(36,78,248,104,14,0x0822,G_BG);
  frame.drawRoundRect(36,78,248,104,14,PEACH);
  frame.setTextDatum(MC_DATUM);
  frame.setTextColor(PEACH,0x0822);frame.drawString(title,160,103,4);
  frame.setTextColor(WHITE,0x0822);
  if(l1 && l1[0])frame.drawString(l1,160,135,2);
  if(l2 && l2[0])frame.drawString(l2,160,158,2);
}
static void gStateOverlay(){
  char l1[40];
  if(gState==GS_READY)gOverlay(G_NAMES[gGame-1],G_HINT[gGame-1],"Tap to start");
  else if(gState==GS_PAUSE)gOverlay("PAUSED","Tap to resume","");
  else if(gState==GS_OVER){
    snprintf(l1,sizeof(l1),"Score %d    Best %u",gScore,(unsigned)gBest[gGame-1]);
    gOverlay(gNewBest?"NEW BEST!":"GAME OVER",l1,"Tap to play again");
  }
}
static void gFinish(){
  gState=GS_OVER;gStateAt=millis();gNewBest=false;
  int i=gGame-1;
  if(gScore>(int)gBest[i]){
    gBest[i]=(uint16_t)gScore;gNewBest=true;
    prefs.putUShort(G_KEYS[i],gBest[i]);
  }
}

// =====================================================================
//  1. MARBLE MAZE
// =====================================================================
static constexpr int MZ_C=31, MZ_R=19, MZ_T=10, MZ_OX=5, MZ_OY=45;
static uint8_t mz[MZ_R][MZ_C];
static float mzX=15,mzY=15,mzVX=0,mzVY=0,mzTime=45;
static const int8_t MZ_DX[4]={1,-1,0,0}, MZ_DY[4]={0,0,1,-1};

static void mzGenerate(){
  memset(mz,1,sizeof(mz));
  uint8_t stx[135],sty[135];int sp=1;
  stx[0]=0;sty[0]=0;mz[1][1]=0;
  while(sp>0){
    int cx=stx[sp-1],cy=sty[sp-1];
    int dirs[4]={0,1,2,3};
    for(int i=3;i>0;i--){int j=random(0,i+1);int t=dirs[i];dirs[i]=dirs[j];dirs[j]=t;}
    bool moved=false;
    for(int k=0;k<4;k++){
      int d=dirs[k],nx=cx+MZ_DX[d],ny=cy+MZ_DY[d];
      if(nx<0||ny<0||nx>=15||ny>=9)continue;
      if(!mz[ny*2+1][nx*2+1])continue;
      mz[cy*2+1+MZ_DY[d]][cx*2+1+MZ_DX[d]]=0;
      mz[ny*2+1][nx*2+1]=0;
      stx[sp]=nx;sty[sp]=ny;sp++;moved=true;break;
    }
    if(!moved)sp--;
  }
  // Knock out a few walls so there are loops and shortcuts (less frustrating).
  for(int i=0;i<14;i++){
    int tx=random(1,MZ_C-1),ty=random(1,MZ_R-1);
    if((tx+ty)&1)mz[ty][tx]=0;
  }
  mzX=MZ_T*1+MZ_T/2;mzY=MZ_T*1+MZ_T/2;mzVX=mzVY=0;
}
static bool mzSolid(float px,float py){
  int tx=(int)floorf(px/MZ_T),ty=(int)floorf(py/MZ_T);
  if(tx<0||ty<0||tx>=MZ_C||ty>=MZ_R)return true;
  return mz[ty][tx]!=0;
}
static bool mzHit(float x,float y){
  const float r=3.2f;
  return mzSolid(x-r,y-r)||mzSolid(x+r,y-r)||mzSolid(x-r,y+r)||mzSolid(x+r,y+r);
}
static void mzStep(float dt){
  mzTime-=dt;
  if(mzTime<=0){mzTime=0;gFinish();return;}
  mzVX+=gTiltH()*470.0f*dt;mzVY+=gTiltV()*470.0f*dt;
  float damp=clampf(1.0f-2.4f*dt,0,1);
  mzVX=clampf(mzVX*damp,-105,105);mzVY=clampf(mzVY*damp,-105,105);
  float nx=mzX+mzVX*dt;
  if(mzHit(nx,mzY))mzVX=-mzVX*0.25f;else mzX=nx;
  float ny=mzY+mzVY*dt;
  if(mzHit(mzX,ny))mzVY=-mzVY*0.25f;else mzY=ny;
  float gx=(MZ_C-2)*MZ_T+MZ_T/2.0f,gy=(MZ_R-2)*MZ_T+MZ_T/2.0f;
  float dx=mzX-gx,dy=mzY-gy;
  if(dx*dx+dy*dy<49){
    gScore++;
    mzTime=fminf(mzTime+10.0f,60.0f);
    gBurst(MZ_OX+gx,MZ_OY+gy,0x07E0,14);
    mzGenerate();
  }
}
static void mzDraw(){
  uint32_t ms=millis();
  frame.fillSprite(0x0822);
  frame.fillRect(MZ_OX,MZ_OY,MZ_C*MZ_T,MZ_R*MZ_T,0x18C5);
  for(int r=0;r<MZ_R;r++)for(int c=0;c<MZ_C;c++){
    if(!mz[r][c])continue;
    int x=MZ_OX+c*MZ_T,y=MZ_OY+r*MZ_T;
    frame.fillRect(x,y,MZ_T,MZ_T,0x4A7D);
    if(r==0||!mz[r-1][c])frame.drawFastHLine(x,y,MZ_T,0x7C1F);
  }
  float gx=MZ_OX+(MZ_C-2)*MZ_T+MZ_T/2.0f,gy=MZ_OY+(MZ_R-2)*MZ_T+MZ_T/2.0f;
  float p=0.5f+0.5f*sinf(ms*0.006f);
  frame.fillSmoothCircle((int)gx,(int)gy,(int)(3+p*2.5f),0x07E0,0x18C5);
  frame.drawSmoothCircle((int)gx,(int)gy,(int)(6+p*2.0f),0x07E0,0x18C5);
  int bx=MZ_OX+(int)mzX,by=MZ_OY+(int)mzY;
  frame.fillSmoothCircle(bx+1,by+2,4,0x0841,0x18C5);
  frame.fillSmoothCircle(bx,by,4,0xFD20,0x18C5);
  frame.fillSmoothCircle(bx-1,by-1,1,WHITE,0xFD20);
  gPartsDraw();
  float frac=clampf(mzTime/60.0f,0,1);
  frame.fillRect(0,39,320,4,0x2947);
  frame.fillRect(0,39,(int)(320*frac),4,frac<0.25f?0xF800:PEACH);
  char right[24];snprintf(right,sizeof(right),"Maze %d   %ds",gScore+1,(int)ceilf(mzTime));
  gBar("Marble Maze",right);
}

// =====================================================================
//  2. HEART CATCHER
// =====================================================================
struct GItem{float x,y,vy;uint8_t type;bool on;}; // 0 heart, 1 star, 2 bomb
static GItem gi[10];
static float chX=160,chFlash=0;
static int chLives=3,chCombo=0;
static uint32_t chNext=0;

static void chStep(float dt,uint32_t ms){
  float target=clampf(160.0f+gTiltH()*520.0f,28,292);
  chX+=(target-chX)*clampf(dt*12.0f,0,1);
  if(chFlash>0)chFlash-=dt;
  if((int32_t)(ms-chNext)>=0){
    chNext=ms+(uint32_t)max(300,900-gScore*8)+(uint32_t)random(0,220);
    for(int i=0;i<10;i++){
      if(gi[i].on)continue;
      int bombPct=22+min(gScore/4,16),r=random(100);
      gi[i].type=r<bombPct?2:(r<bombPct+8?1:0);
      gi[i].x=(float)random(16,305);gi[i].y=-10;
      gi[i].vy=80.0f+fminf(gScore*1.5f,110.0f)+random(0,40);
      gi[i].on=true;break;
    }
  }
  for(int i=0;i<10;i++){
    GItem &it=gi[i];
    if(!it.on)continue;
    it.y+=it.vy*dt;
    if(it.y>=206 && it.y<=224 && fabsf(it.x-chX)<=28){
      it.on=false;
      if(it.type==0){chCombo++;gScore+=1+chCombo/10;gBurst(it.x,it.y,0xF9B3,8);}
      else if(it.type==1){chCombo+=2;gScore+=5;gBurst(it.x,it.y,0xFFE0,12);}
      else{chLives--;chCombo=0;chFlash=0.3f;gBurst(it.x,it.y,0xFD20,14);}
    }else if(it.y>250){
      it.on=false;
      if(it.type==0){chLives--;chCombo=0;}
    }
  }
  if(chLives<=0)gFinish();
}
static void chDraw(){
  uint32_t ms=millis();
  frame.fillSprite(chFlash>0?blend565(G_BG,0xF800,clampf(chFlash*1.6f,0,0.5f)):G_BG);
  for(int i=0;i<22;i++){ // twinkling background stars
    int sx=(i*89+17)%320,sy=40+(i*47)%190;
    if(((ms/400)+i)%5)frame.drawPixel(sx,sy,0x6B4D);
  }
  for(int i=0;i<10;i++){
    GItem &it=gi[i];
    if(!it.on)continue;
    int x=(int)it.x,y=(int)it.y;
    if(it.type==0)gHeart(x,y,8,0xF9B3,G_BG);
    else if(it.type==1){
      frame.fillTriangle(x,y-10,x-9,y+6,x+9,y+6,0xFFE0);
      frame.fillTriangle(x,y+10,x-9,y-4,x+9,y-4,0xFFE0);
    }else{
      frame.fillSmoothCircle(x,y,8,0x2104,G_BG);
      frame.fillSmoothCircle(x-3,y-3,2,0x6B4D,0x2104);
      frame.drawLine(x+4,y-7,x+8,y-11,0xBDF7);
      frame.fillCircle(x+9,y-12,2+(int)((ms/90)%2),0xFD20);
    }
  }
  int bx=(int)chX;
  frame.fillSmoothRoundRect(bx-27,208,54,20,7,PEACH,G_BG);
  frame.fillRect(bx-27,208,54,4,0xFBD0);
  frame.fillCircle(bx-8,219,2,0x4208);frame.fillCircle(bx+8,219,2,0x4208);
  frame.drawLine(bx-3,222,bx,224,0x4208);frame.drawLine(bx,224,bx+3,222,0x4208);
  gPartsDraw();
  for(int i=0;i<chLives;i++)gHeart(18+i*22,54,7,0xF9B3,G_BG);
  char right[28];
  if(chCombo>=3)snprintf(right,sizeof(right),"%d  combo %d",gScore,chCombo);
  else snprintf(right,sizeof(right),"Score %d",gScore);
  gBar("Heart Catcher",right);
}

// =====================================================================
//  3. PEACH HOP
// =====================================================================
static constexpr int HP_W=46;
struct GPlat{float x,y,vx;uint8_t type;bool on;}; // 0 normal,1 moving,2 crumble,3 spring
static GPlat hp[8];
static float hpX=160,hpY=212,hpVY=0,hpHeight=0,hpSquash=0;
static int hpDir=1;

static void hpMake(int i,float y){
  int r=random(100);
  hp[i].y=y;hp[i].x=(float)random(6,268);hp[i].vx=0;hp[i].on=true;hp[i].type=0;
  if(gScore>6 && r<22){hp[i].type=1;hp[i].vx=(random(2)?1.0f:-1.0f)*(35.0f+(float)min(gScore,60));}
  else if(gScore>14 && r<38)hp[i].type=2;
  else if(r>92)hp[i].type=3;
}
static void hpInit(){
  hpHeight=0;hpX=160;hpY=212;hpVY=-470;hpDir=1;hpSquash=0;
  float y=226;
  for(int i=0;i<8;i++){hpMake(i,y);y-=random(36,66);}
  hp[0].x=137;hp[0].y=226;hp[0].type=0;hp[0].vx=0;
}
static void hpRecycle(){
  for(int i=0;i<8;i++){
    if(hp[i].y<=246)continue;
    float top=999;
    for(int j=0;j<8;j++)if(hp[j].y<top)top=hp[j].y;
    int gapHi=min(96,64+gScore/6);
    hpMake(i,top-random(34,gapHi+1));
  }
}
static void hpStep(float dt){
  float prev=hpY;
  hpVY+=950.0f*dt;hpY+=hpVY*dt;
  float h=clampf(gTiltH()*750.0f,-240,240);
  hpX+=h*dt;
  if(hpX<-6)hpX=326;else if(hpX>326)hpX=-6;
  if(h>15)hpDir=1;else if(h<-15)hpDir=-1;
  for(int i=0;i<8;i++){
    if(!hp[i].on || hp[i].type!=1)continue;
    hp[i].x+=hp[i].vx*dt;
    if(hp[i].x<4){hp[i].x=4;hp[i].vx=-hp[i].vx;}
    if(hp[i].x>270){hp[i].x=270;hp[i].vx=-hp[i].vx;}
  }
  if(hpVY>0){
    for(int i=0;i<8;i++){
      GPlat &p=hp[i];
      if(p.on && prev<=p.y+2 && hpY>=p.y && hpX>p.x-6 && hpX<p.x+HP_W+6){
        hpY=p.y;hpVY=(p.type==3)?-780.0f:-470.0f;hpSquash=0.3f;
        gBurst(hpX,hpY,p.type==3?0x07E0:0xFFDF,5);
        if(p.type==2){p.on=false;gBurst(p.x+HP_W/2,p.y,0xBB8A,10);}
        break;
      }
    }
  }
  hpSquash=fmaxf(0,hpSquash-dt*1.6f);
  if(hpY<110){
    float d=110-hpY;hpY=110;hpHeight+=d;
    for(int i=0;i<8;i++)hp[i].y+=d;
    hpRecycle();
  }
  gScore=(int)(hpHeight/10);
  if(hpY>252)gFinish();
}
static void hpDraw(){
  float k=clampf(hpHeight/4000.0f,0,1);
  uint16_t top=blend565(0x1085,0x0000,k),bot=blend565(0x6B0E,0x1085,k);
  for(int b=0;b<8;b++)frame.fillRect(0,37+b*26,320,26,blend565(top,bot,b/7.0f));
  for(int i=0;i<18;i++){
    int sx=(i*97+13)%320;
    int sy=38+(i*53+(int)(hpHeight*0.2f*(1+(i%3)*0.5f)))%200;
    frame.drawPixel(sx,sy,0xCE79);
  }
  for(int i=0;i<8;i++){
    GPlat &p=hp[i];
    if(!p.on || p.y<30 || p.y>245)continue;
    uint16_t col=p.type==1?0x4DDF:(p.type==2?0xBB8A:0x4DE9);
    frame.fillSmoothRoundRect((int)p.x,(int)p.y,HP_W,8,4,col,0x1085);
    frame.drawFastHLine((int)p.x+4,(int)p.y+1,HP_W-8,blend565(col,WHITE,0.35f));
    if(p.type==3){
      int sx=(int)p.x+HP_W/2;
      frame.drawLine(sx-5,(int)p.y,sx+5,(int)p.y-4,WHITE);
      frame.drawLine(sx+5,(int)p.y-4,sx-5,(int)p.y-8,WHITE);
      frame.drawLine(sx-5,(int)p.y-8,sx+5,(int)p.y-12,WHITE);
    }
    if(p.type==2){frame.drawLine((int)p.x+14,(int)p.y,(int)p.x+18,(int)p.y+7,0x6B4D);frame.drawLine((int)p.x+30,(int)p.y,(int)p.x+26,(int)p.y+7,0x6B4D);}
  }
  // Peach character: squashes on bounce, looks where it is heading.
  float sq=hpSquash;
  int rx=(int)(11*(1+sq)),ry=(int)(11*(1-sq*0.8f));
  int cx=(int)hpX,cy=(int)hpY-ry;
  if(hpVY<0 && sq<0.05f){ // little legs tuck in while rising
    frame.drawFastVLine(cx-4,(int)hpY-1,3,0xFBD0);frame.drawFastVLine(cx+4,(int)hpY-1,3,0xFBD0);
  }
  frame.fillEllipse(cx,cy,rx,ry,PEACH);
  frame.fillEllipse(cx-3,cy-3,3,2,0xFDF7);
  frame.fillTriangle(cx,cy-ry,cx+7,cy-ry-5,cx+2,cy-ry+1,0x07E0);
  int ex=cx+hpDir*2;
  frame.fillCircle(ex-4,cy-1,2,WHITE);frame.fillCircle(ex+4,cy-1,2,WHITE);
  frame.fillCircle(ex-4+hpDir,cy-1,1,0x0000);frame.fillCircle(ex+4+hpDir,cy-1,1,0x0000);
  frame.fillCircle(ex-7,cy+3,2,ROSE);frame.fillCircle(ex+7,cy+3,2,ROSE);
  gPartsDraw();
  char right[20];snprintf(right,sizeof(right),"%d m",gScore);
  gBar("Peach Hop",right);
}

// =====================================================================
//  4. PEACH SAYS  (Simon, touch only)
// =====================================================================
static const uint16_t SQ_COL[4]={0xF9B3,0x07FF,0xFFE0,0x07E0};
static uint8_t sqSeq[48];
static int sqLen=0,sqShow=0,sqIn=0,sqLit=-1;
static uint8_t sqMode=0; // 0 pause, 1 lit, 2 gap, 3 input, 4 failed
static uint32_t sqAt=0,sqLitUntil=0;

static void sqAddStep(){
  if(sqLen<48)sqSeq[sqLen++]=random(0,4);
  sqShow=0;sqIn=0;sqMode=0;sqAt=millis()+800;
}
static void sqInit(){sqLen=0;sqLit=-1;sqAddStep();sqAt=millis()+700;}
static void sqStep(uint32_t ms){
  uint32_t litMs=(uint32_t)max(220,520-sqLen*14),gapMs=(uint32_t)max(90,200-sqLen*5);
  if(sqMode==0 && (int32_t)(ms-sqAt)>=0){
    sqLit=sqSeq[sqShow];sqLitUntil=ms+litMs;sqMode=1;
  }else if(sqMode==1 && (int32_t)(ms-sqLitUntil)>=0){
    sqLit=-1;sqAt=ms+gapMs;sqMode=2;
  }else if(sqMode==2 && (int32_t)(ms-sqAt)>=0){
    sqShow++;
    if(sqShow>=sqLen){sqMode=3;sqIn=0;sqAt=ms;}
    else{sqLit=sqSeq[sqShow];sqLitUntil=ms+litMs;sqMode=1;}
  }else if(sqMode==3){
    if(sqLit>=0 && (int32_t)(ms-sqLitUntil)>=0)sqLit=-1;
    if(ms-sqAt>6000){sqMode=4;gFinish();} // took too long
  }
}
static void sqPress(int x,int y){
  if(sqMode!=3)return;
  if(x<8||x>=312||y<44||y>=230)return;
  int q=(x>=160?1:0)+(y>=140?2:0);
  uint32_t ms=millis();
  sqLit=q;sqLitUntil=ms+170;sqAt=ms;
  if(q==sqSeq[sqIn]){
    sqIn++;
    if(sqIn>=sqLen){gScore=sqLen;sqAddStep();}
  }else{sqMode=4;gFinish();}
}
static void sqDraw(){
  frame.fillSprite(G_BG);
  for(int q=0;q<4;q++){
    int qx=8+(q&1)*158,qy=44+(q>>1)*96;
    bool lit=(q==sqLit);
    uint16_t col=lit?blend565(SQ_COL[q],WHITE,0.35f):blend565(SQ_COL[q],BLACK,0.62f);
    frame.fillSmoothRoundRect(qx,qy,146,90,16,col,G_BG);
    if(lit)frame.drawRoundRect(qx-2,qy-2,150,94,18,SQ_COL[q]);
  }
  frame.fillSmoothCircle(160,139,29,PEACH,G_BG);
  frame.fillSmoothCircle(160,139,26,0x0822,PEACH);
  char n[8];snprintf(n,sizeof(n),"%d",sqLen);
  frame.setTextDatum(MC_DATUM);frame.setTextColor(WHITE,0x0822);
  frame.drawString(n,160,140,4);
  gBar("Peach Says",sqMode==3?"Your turn":(sqMode==4?"Oops!":"Watch"));
}

// =====================================================================
//  HUB + glue
// =====================================================================
static void gIcon(int i,int cx,int cy){
  const uint16_t c=WHITE,col=G_COL[i];
  if(i==0){
    frame.drawRect(cx-18,cy-14,36,28,c);
    frame.drawFastVLine(cx-6,cy-14,18,c);frame.drawFastVLine(cx+6,cy-4,18,c);
    frame.fillSmoothCircle(cx-12,cy-8,3,0xFD20,col);
    frame.fillSmoothCircle(cx+12,cy+8,3,0x07E0,col);
  }else if(i==1){
    gHeart(cx,cy-2,14,c,col);
  }else if(i==2){
    frame.fillSmoothCircle(cx,cy-5,10,PEACH,col);
    frame.fillTriangle(cx,cy-15,cx+6,cy-19,cx+2,cy-12,0x07E0);
    frame.fillSmoothRoundRect(cx-18,cy+8,36,6,3,c,col);
  }else{
    for(int q=0;q<4;q++)
      frame.fillSmoothRoundRect(cx-17+(q&1)*18,cy-14+(q>>1)*15,16,13,4,q==1?c:blend565(c,col,0.45f),col);
  }
}
static void gDrawHub(){
  frame.fillSprite(G_BG);
  for(int i=0;i<4;i++){
    int x=8+(i%2)*156,y=46+(i/2)*92,w=148,h=84;
    uint16_t c=G_COL[i];
    frame.fillSmoothRoundRect(x,y,w,h,10,c,G_BG);
    frame.drawFastHLine(x+10,y+1,w-20,blend565(c,WHITE,0.28f));
    gIcon(i,x+w/2,y+30);
    frame.setTextDatum(MC_DATUM);frame.setTextColor(WHITE,c);
    frame.drawString(G_NAMES[i],x+w/2,y+h-26,2);
    char best[20];snprintf(best,sizeof(best),"Best: %u",(unsigned)gBest[i]);
    frame.drawString(best,x+w/2,y+h-10,1);
  }
  gBar("Motion Arcade","");
}
static void gInitGame(){
  gScore=0;gNewBest=false;
  memset(gParts,0,sizeof(gParts));
  switch(gGame){
    case G_MAZE: mzTime=45;mzGenerate();break;
    case G_CATCH: memset(gi,0,sizeof(gi));chX=160;chLives=3;chCombo=0;chFlash=0;chNext=millis()+800;break;
    case G_JUMP: hpInit();break;
    case G_SAYS: sqInit();break;
    default:break;
  }
}
static void gSelect(int game){
  gGame=game;gInitGame();gState=GS_READY;gStateAt=millis();
}
static void gStart(){
  gInitGame();gState=GS_PLAY;gLastMs=millis();
}
static void gamesOpen(){
  for(int i=0;i<4;i++)gBest[i]=prefs.getUShort(G_KEYS[i],0);
  gGame=G_HUB;gState=GS_READY;gLastMs=millis();
  memset(gParts,0,sizeof(gParts));
}
static void gamesUpdate(){
  if(screenMode!=SCREEN_GAME)return;
  uint32_t ms=millis();
  float dt=clampf((ms-gLastMs)*0.001f,0,0.05f);gLastMs=ms;
  gPartsStep(dt);
  if(gGame==G_HUB || gState!=GS_PLAY)return;
  switch(gGame){
    case G_MAZE:  mzStep(dt);break;
    case G_CATCH: chStep(dt,ms);break;
    case G_JUMP:  hpStep(dt);break;
    case G_SAYS:  sqStep(ms);break;
  }
}
static void gamesDraw(){
  switch(gGame){
    case G_MAZE:  mzDraw();break;
    case G_CATCH: chDraw();break;
    case G_JUMP:  hpDraw();break;
    case G_SAYS:  sqDraw();break;
    default: gDrawHub();present();return;
  }
  if(gState!=GS_PLAY)gStateOverlay();
  present();
}
// Called from handleTouch() on finger release.
static void gamesTouch(int sx,int sy,int ex,int ey,bool tap,uint32_t dur){
  (void)ex;(void)ey;
  if(tap && sy<40 && sx<84){
    if(gGame==G_HUB)openMenu();else gGame=G_HUB;
    return;
  }
  if(gGame==G_HUB){
    if(tap && sy>=46){
      int col=sx<160?0:1,row=(sy-46)/92;
      if(row<2)gSelect(row*2+col+1);
    }
    return;
  }
  if(gGame==G_SAYS && gState==GS_PLAY){if(tap)sqPress(sx,sy);return;}
  if(tap && dur>900){calibrateMPU();return;} // long press = re-level the tilt sensor
  if(!tap)return;
  if(gState==GS_READY){gStart();}
  else if(gState==GS_OVER){if(millis()-gStateAt>600)gStart();}
  else if(gState==GS_PLAY){gState=GS_PAUSE;}
  else if(gState==GS_PAUSE){gState=GS_PLAY;gLastMs=millis();}
}

void drawApp(){
  if(screenMode==SCREEN_MENU){drawMenu();return;}
  if(screenMode==SCREEN_FACES){drawSelector();return;}
  if(screenMode==SCREEN_GALLERY){drawGallery();return;}
  if(screenMode==SCREEN_WIFI){drawWiFiSetup();return;}
  if(screenMode==SCREEN_MEDIA_IMAGES || screenMode==SCREEN_MEDIA_VIDEOS){mediaDrawViewer();return;}
  if(screenMode==SCREEN_MEDIA_PIN){mediaDrawPin();return;}
  if(screenMode==SCREEN_MEDIA_SLIDESHOW){mediaDrawSlideshow();return;}
  if(screenMode==SCREEN_MEDIA_DOCUMENT){drawMediaDocument();return;}
  if(screenMode==SCREEN_WEATHER){drawWeatherScreen();return;}
  if(screenMode==SCREEN_ROBOT){drawRobotEyes();return;}
  if(screenMode==SCREEN_MEDIA){drawMediaMenu();return;}
  if(screenMode==SCREEN_GAME){gamesDraw();return;}
  if(screenMode==SCREEN_STUDY){
    const uint16_t bg=0x1025;
    appHeader("Focus Timer");
    frame.setTextDatum(MC_DATUM);frame.setTextColor(WHITE,bg);
    char timeText[12];snprintf(timeText,sizeof(timeText),"%02lu:%02lu",
      (unsigned long)(studyRemaining/60),(unsigned long)(studyRemaining%60));
    frame.drawString(timeText,160,101,7);
    // Progress bar shows how much of the 25 minutes is done.
    frame.fillSmoothRoundRect(35,134,250,8,4,0x2947,bg);
    int fillW=lroundf(250.0f*(float)(STUDY_TOTAL-studyRemaining)/(float)STUDY_TOTAL);
    if(fillW>=8)frame.fillSmoothRoundRect(35,134,fillW,8,4,PEACH,0x2947);
    frame.fillSmoothRoundRect(35,153,250,48,10,studyRunning?0xC1A4:0x05A9,bg);
    frame.setTextColor(WHITE,studyRunning?0xC1A4:0x05A9);
    frame.drawString(studyRunning?"PAUSE":"START / RESUME",160,177,2);
    frame.setTextColor(0xC618,bg);frame.drawString(motivation[(millis()/60000UL)%6],160,221,2);
    present();
  }
}
void openMenu(){slideDir=(screenMode==SCREEN_CLOCK)?2:-1;screenMode=SCREEN_MENU;selector=false;drawMenu();}
void openApp(int i){
  slideDir=1;
  if(i==0){screenMode=SCREEN_FACES;selector=true;drawSelector();return;}
  const ScreenMode routes[8]={SCREEN_FACES,SCREEN_WEATHER,SCREEN_ROBOT,SCREEN_STUDY,SCREEN_MEDIA,SCREEN_WIFI,SCREEN_GAME,SCREEN_GALLERY};
  screenMode=routes[i];
  if(screenMode==SCREEN_MEDIA){
    mediaUnlocked=false;mediaPinInput="";screenMode=SCREEN_MEDIA_PIN;
    mediaDrawPin();return;
  }
  if(screenMode==SCREEN_GALLERY){galleryIndex=0;photoUiHidden=false;galleryScan();drawGallery();return;}
  if(screenMode==SCREEN_STUDY)studyLastTick=millis();
  if(screenMode==SCREEN_GAME)gamesOpen();
  drawApp();
}
void renderClock(bool force=false) {
  static DateTime cached(2026,1,1,0,0,0);
  static uint32_t cacheAt=0,secEdgeMs=0;
  static int lastSecSeen=-1;
  bool analog=(face==2||face==3);
  // Analog faces poll the RTC every 40 ms so the second hand sweeps smoothly.
  if(force || millis()-cacheAt>=(analog?40UL:950UL)) {cached=nowTime();cacheAt=millis();}
  DateTime dt=cached;
  if(dt.second()!=lastSecSeen){lastSecSeen=dt.second();secEdgeMs=millis();}
  if(screenMode!=SCREEN_CLOCK) return;
  bool fast=analog||face==1||face==6||face==7||(face==0&&flipBusy);
  if(!force && !fast && dt.second()==lastDisplayedSecond) return;
  uint32_t gap=(face==7)?90:(analog?30:55);
  if(!force && fast && millis()-lastDanceFrame<gap) return;
  if(fast) lastDanceFrame=millis();
  lastDisplayedSecond=dt.second();
  float sub=fminf((millis()-secEdgeMs)/1000.0f,0.999f);
  if(selector) {drawSelector();return;}
  if(face==5) {if(force)photoPainted=false;drawPhotoClockFast(dt,force);return;}
  if(face==0) drawFlip(dt);
  else if(face==1) drawAurora(dt,millis());
  else if(face==2) drawAnalog(dt,false,sub);
  else if(face==3) drawAnalog(dt,true,sub);
  else if(face==4) drawBlush(dt);
  else if(face==6) drawDisco(dt,millis());
  else drawDancingCat(dt,millis());
  present();
}
bool getTouchXY(int &x,int &y) {
  if(!touch.touched()) return false;
  TS_Point p=touch.getPoint();
  int a=SWAP_XY?p.y:p.x,b=SWAP_XY?p.x:p.y;
  x=constrain(map(a,TOUCH_X_MIN,TOUCH_X_MAX,0,W-1),0,W-1);
  y=constrain(map(b,TOUCH_Y_MIN,TOUCH_Y_MAX,0,H-1),0,H-1);
  if(REVERSE_X) x=W-1-x;
  if(REVERSE_Y) y=H-1-y;
  return true;
}
void chooseFace(uint8_t selected,int8_t dir=1) {
  slideDir=dir;
  flipShown[0]='-'; // re-sync flip digits so no stale roll plays
  screenMode=SCREEN_CLOCK;selector=false;
  face=selected%8;
  prefs.putUChar("face",face);
  photoPainted=false;
  lastDisplayedSecond=-1;
  renderClock(true);
}
// Two quick, stationary taps anywhere return to the Metro home screen.
// The second tap is consumed so it cannot also open a tile or press a button.
static constexpr uint32_t HOME_DOUBLE_TAP_MS=330;
static bool homeTapAllowed(){

  switch(screenMode){

    case SCREEN_MENU: case SCREEN_FACES: case SCREEN_WIFI: case SCREEN_MEDIA_PIN:

    case SCREEN_STUDY: case SCREEN_GAME: case SCREEN_GALLERY: case SCREEN_MEDIA_IMAGES:

    case SCREEN_MEDIA_VIDEOS: case SCREEN_MEDIA_DOCUMENT: case SCREEN_MEDIA_SLIDESHOW: return false;

    default: return true;   // clock, robot, weather, love menu

  }

}
void handleTouch(){
  static bool wasDown=false;
  static bool consumeSecondTap=false;
  static int sx=0,sy=0,ex=0,ey=0;
  static int lastTapX=0,lastTapY=0;
  static uint32_t downAt=0,lastTapAt=0;
  int x,y;bool down=getTouchXY(x,y);
  uint32_t now=millis();
  static ScreenMode seenMode=screenMode;
  if(seenMode!=screenMode){seenMode=screenMode;lastTapAt=0;}
  if(down && !wasDown){
    sx=ex=x;sy=ey=y;downAt=now;
    if(homeTapAllowed() && lastTapAt && (uint32_t)(now-lastTapAt)<=HOME_DOUBLE_TAP_MS &&
       abs(x-lastTapX)<75 && abs(y-lastTapY)<75){
      lastTapAt=0;
      consumeSecondTap=true;
      // Always return home, regardless of the currently displayed screen.
      // Do not redraw if already home: this avoids an unnecessary transition.
      if(screenMode!=SCREEN_MENU)openMenu();
      Serial.println("Touch: double tap -> Metro home");
    }
  }
  if(consumeSecondTap){
    if(!down){consumeSecondTap=false;wasDown=false;}
    else wasDown=true;
    return;
  }
  if(down){ex=x;ey=y;}
  if(!down && wasDown){
    int dx=ex-sx,dy=ey-sy;
    uint32_t duration=millis()-downAt;
    bool tap=abs(dx)<25 && abs(dy)<25;
    bool swipeH=abs(dx)>45 && abs(dx)>abs(dy);
    bool backHit=(sy<40 && sx<55);
    // Only a short, nearly stationary press qualifies as the first tap.
    // A swipe or long press cancels the double-tap sequence.
    if(tap && duration<=250){lastTapAt=now;lastTapX=ex;lastTapY=ey;}
    else lastTapAt=0;
    if(screenMode==SCREEN_CLOCK){
      if(dy< -45 || duration>=650){openMenu();}
      else if(abs(dx)>60 && abs(dx)>abs(dy))chooseFace((face+(dx<0?1:7))%8,dx<0?1:-1);
    }else if(screenMode==SCREEN_MENU){
      if(duration>900 && abs(dx)<20 && abs(dy)<20){screenMode=SCREEN_CLOCK;renderClock(true);}
      else if(abs(dy)>20 && abs(dy)>abs(dx)){
        drawMenu();
      }else if(abs(dx)<20 && abs(dy)<20){
        for(int i=0;i<8;i++){
          MetroTile t=metro[i];int ty=t.y-menuScroll;
          if(sx>=t.x && sx<t.x+t.w && sy>=ty && sy<ty+t.h){openApp(i);break;}
        }
      }
    }else if(screenMode==SCREEN_FACES){
      if(sy<37){openMenu();}
      else if(abs(dx)<30 && abs(dy)<30 && sy>=39 && sy<223){
        int row=(sy-39)/46,col=sx>=166?1:0;
        if(row<4)chooseFace(row*2+col);
      }
    }else if(screenMode==SCREEN_MEDIA_PIN){
      if(tap)mediaPinKey(sx,sy);
    }else if(screenMode==SCREEN_MEDIA){
      if(backHit){mediaLock();openMenu();}
      else if(tap && sy<38 && sx>=228){mediaSyncAll();drawMediaMenu();}
      else if(tap && sy>=46 && sy<204){
        int idx=(sy<125?0:2)+(sx<160?0:1);
        if(idx==3)mediaEnterSlideshow();else mediaEnter(idx);
      }
    }else if(screenMode==SCREEN_MEDIA_SLIDESHOW){
      if(tap && sy<43 && sx<88){peachLoading("Returning to Media Hub");slideDir=0;screenMode=SCREEN_MEDIA;drawMediaMenu();}
      else if(swipeH && mediaCounts[0]>1){
        int dir=dx<0?1:-1;
        mediaIndex[0]=(mediaIndex[0]+mediaCounts[0]+dir)%mediaCounts[0];
        mediaSlideNext=millis()+MEDIA_SLIDE_INTERVAL_MS;slideDir=dir>0?1:-1;mediaDrawSlideshow();
      }
    }else if(screenMode==SCREEN_MEDIA_IMAGES || screenMode==SCREEN_MEDIA_VIDEOS){
      int kind=screenMode==SCREEN_MEDIA_IMAGES?0:1;
      if(swipeH){mediaViewerStep(kind,dx<0?1:-1);}
      else if(tap){
        if(kind==0 && photoUiHidden){photoUiHidden=false;drawApp();}
        else if(sy<38 && sx<84){mediaBackToMenu();}
        else if(sy>=203){
          if(sx<104)mediaViewerStep(kind,-1);
          else if(sx>=216)mediaViewerStep(kind,1);
          else if(kind==0){mediaSyncAll();mediaIndex[0]=min(mediaIndex[0],max(0,(int)mediaCounts[0]-1));drawApp();}
        }else if(kind==0 && mediaCounts[0]>0){photoUiHidden=true;drawApp();} // tap picture: hide buttons
      }
    }else if(screenMode==SCREEN_MEDIA_DOCUMENT){
      if(tap && sy<40 && sx<84){mediaBackToMenu();}
      else if(tap && sy>=202){
        int btn=constrain(sx/80,0,3);
        if(btn==0)mediaLetterStep(-1);
        else if(btn==1)mediaLetterScroll(-3);
        else if(btn==2)mediaLetterScroll(3);
        else mediaLetterStep(1);
      }
      else if(swipeH)mediaLetterStep(dx<0?1:-1);
      else if(abs(dy)>25 && abs(dy)>abs(dx))mediaLetterScroll(dy<0?3:-3);
    }else if(screenMode==SCREEN_ROBOT){
      lastInteract=millis();
      if(dy < -45 && abs(dy)>abs(dx))openMenu();
      else if(tap && duration>900){calibrateMPU();setEmotion(EM_HAPPY,1200);}
      else if(tap){
        static uint8_t k=0;
        const uint8_t pick[5]={EM_BLUSH,EM_WINK,EM_EXCITED,EM_HAPPY,EM_STARTLED};
        setEmotion(pick[k++%5],1600);
      }
    }else if(screenMode==SCREEN_GALLERY){
      if(swipeH && galleryCount>1){galleryStep(dx<0?1:-1);}
      else if(tap){
        if(photoUiHidden){photoUiHidden=false;drawGallery();}
        else if(sy<38 && sx<84){openMenu();}
        else if(galleryCount>0 && sy>=203){
          if(sx<104)galleryStep(-1);
          else if(sx>=216)galleryStep(1);
          else if(sx>=108 && sx<212){
            // The middle button is dedicated to selecting the clock photo.
            bool saved=gallerySetPhotoClock();
            galleryToast(saved?"Photo Clock photo saved":"Could not save photo");
            delay(600);
            photoUiHidden=false;
            drawGallery();
          }
        }else if(galleryCount>0){photoUiHidden=true;drawGallery();}
      }
    }else if(backHit){
      openMenu();
    }else if(screenMode==SCREEN_STUDY){
      if(sy>145 && sy<210){studyRunning=!studyRunning;studyLastTick=millis();}
      else if(sy>=65 && sy<140){studyRunning=false;studyRemaining=STUDY_TOTAL;}
      drawApp();
    }else if(screenMode==SCREEN_WIFI){
      if(tap)wifiKeyPress(ex,ey);
    }else if(screenMode==SCREEN_GAME){
      gamesTouch(sx,sy,ex,ey,tap,duration);
      if(screenMode==SCREEN_GAME)drawApp();
    }
  }
  wasDown=down;
}
// ---------- Peach Safe Recovery ----------
// Two independent checkpoint slots. A failed write cannot destroy both copies.
// A checkpoint preserves the study timer and screen, not private Wi-Fi passwords.

static uint32_t peachCheckpointSequence=0;
static uint32_t peachLastCheckpoint=0;
static bool peachRecovered=false;
static uint32_t peachChecksum(const PeachCheckpoint &c){
  const uint8_t *b=(const uint8_t*)&c;
  uint32_t hash=2166136261UL;
  for(size_t i=0;i<sizeof(c)-sizeof(c.checksum);i++){
    hash=(hash^b[i])*16777619UL;
  }
  return hash;
}
static bool peachReadCheckpoint(const char *path,PeachCheckpoint &c){
  File f=SD.open(path,FILE_READ);
  if(!f)return false;
  bool good=f.size()==sizeof(c) && f.read((uint8_t*)&c,sizeof(c))==sizeof(c);
  f.close();
  return good && c.magic==0x50454143UL && c.checksum==peachChecksum(c)
      && c.remaining<=STUDY_TOTAL && c.screen<=SCREEN_MEDIA_SLIDESHOW;
}
static void peachSaveCheckpoint(){
  if(!sdOK)return;
  PeachCheckpoint c={};
  c.magic=0x50454143UL;
  c.sequence=++peachCheckpointSequence;
  c.remaining=studyRemaining;
  c.screen=(uint8_t)screenMode;
  c.running=studyRunning?1:0;
  c.checksum=peachChecksum(c);
  const char *path=(c.sequence&1)?"/peach_a.dat":"/peach_b.dat";
  SD.remove(path);
  File f=SD.open(path,FILE_WRITE);
  if(!f)return;
  size_t written=f.write((const uint8_t*)&c,sizeof(c));
  f.flush();f.close();
  if(written!=sizeof(c))Serial.println("Peach checkpoint write incomplete");
}
static void peachRestoreCheckpoint(){
  if(!sdOK)return;
  PeachCheckpoint a={},b={};
  bool va=peachReadCheckpoint("/peach_a.dat",a);
  bool vb=peachReadCheckpoint("/peach_b.dat",b);
  if(!va && !vb)return;
  PeachCheckpoint c=va && (!vb || (int32_t)(a.sequence-b.sequence)>0)?a:b;
  peachCheckpointSequence=c.sequence;
  studyRemaining=c.remaining;
  studyRunning=c.running && c.remaining>0;
  studyLastTick=millis();
  // Always boot into a stable clock face, rather than restoring a half-drawn UI.
  // Timer state is recovered; user can reopen Study Timer from the launcher.
  peachRecovered=true;
  Serial.printf("Peach recovered: timer %lu sec, running %d, previous screen %u\n",
                (unsigned long)studyRemaining,studyRunning,(unsigned)c.screen);
}
static void peachLogBoot(){
  if(!sdOK)return;
  File f=SD.open("/peach_boot.log",FILE_APPEND);
  if(!f)return;
  f.printf("boot_ms=%lu reset_reason=%d recovered=%d free_heap=%lu\n",
           (unsigned long)millis(),(int)esp_reset_reason(),(int)peachRecovered,
           (unsigned long)ESP.getFreeHeap());
  f.close();
}
void setup() {
  Serial.begin(115200);
  pinMode(TOUCH_CS,OUTPUT);digitalWrite(TOUCH_CS,HIGH);
  pinMode(SD_CS,OUTPUT);digitalWrite(SD_CS,HIGH);
  tft.init();tft.setRotation(1);tft.fillScreen(NAVY);
  SPI.begin(18,19,23,5);
  touch.begin(SPI);touch.setRotation(0);
  // Allocate the frame buffer first, before Wi-Fi takes its share of RAM.
  frame.setColorDepth(USE_16BIT_SPRITE?16:8);
  spriteOK=frame.createSprite(W,H)!=nullptr;
  if(!spriteOK && USE_16BIT_SPRITE){
    Serial.println("16-bit sprite failed; falling back to 8-bit");
    frame.setColorDepth(8);
    spriteOK=frame.createSprite(W,H)!=nullptr;
  }
  peachPhoto16Bit=(frame.getColorDepth()==16);
  Serial.printf("Sprite %s, depth=%d, free heap %u\n",spriteOK?"OK":"FAILED",frame.getColorDepth(),(unsigned)ESP.getFreeHeap());
  if(!spriteOK) {
    tft.setTextColor(WHITE,NAVY);
    tft.drawString("Sprite allocation failed",30,110,2);
    return;
  }
  TJpgDec.setJpgScale(1);
  TJpgDec.setCallback(mediaJpegCallback);
  peachMutex=xSemaphoreCreateMutex();
  prefs.begin("peach-clock",false);
  face=prefs.getUChar("face",0)%8;
  // Photo Clock (face 5) requires slow SD reads. Never use it at startup.
  // Keep Photo Clock available for manual selection after boot.
  if(face==5){
    face=0; // Midnight Flip: fast, no SD photo required
    prefs.putUChar("face",face);
    Serial.println("Startup: saved Photo Clock replaced with Midnight Flip");
  }
  photoClockPath=prefs.getString("photoPath","/clocks/photo.bmp");
  wifiSSID=prefs.getString("ssid","");
  wifiPassword=prefs.getString("pass","");
  if(wifiSSID.length())wifiStartConnect();
  Wire.begin(21,22);
  pinMode(PET_PIN,INPUT);
  initMPU();
  rtcOK=rtc.begin();
  if(rtcOK && !rtc.isrunning()) {
    Serial.println("DS1307 stopped; setting compile time");
    rtc.adjust(DateTime(F(__DATE__),F(__TIME__)));
  }
  if(!rtcOK) {
    Serial.println("DS1307 not found; using compile-time fallback");
    fallbackEpoch=DateTime(F(__DATE__),F(__TIME__)).unixtime();
    fallbackMillis=millis();
  }
  // Start SD at a conservative SPI speed. A high initial clock can prevent
  // some cards/modules from mounting, particularly with long jumper wires.
  pinMode(SD_CS,OUTPUT);
  digitalWrite(SD_CS,HIGH);
  digitalWrite(TOUCH_CS,HIGH);
  sdSPI.begin(SD_SCK,SD_MISO,SD_MOSI,SD_CS);
  const uint32_t sdInitHz[]={500000UL,500000UL,500000UL}; // Stable with externally powered SD module
  for(unsigned attempt=0;attempt<sizeof(sdInitHz)/sizeof(sdInitHz[0]) && !sdOK;attempt++){
    Serial.printf("SD: mounting on HSPI CS=%d SCK=%d MISO=%d MOSI=%d at %lu Hz\n",
                  SD_CS,SD_SCK,SD_MISO,SD_MOSI,(unsigned long)sdInitHz[attempt]);
    digitalWrite(SD_CS,HIGH);
    digitalWrite(TOUCH_CS,HIGH);
    sdOK=SD.begin(SD_CS,sdSPI,sdInitHz[attempt]);
    if(!sdOK){
      Serial.printf("SD: mount attempt %u failed\n",attempt+1);
      SD.end();
      delay(250);
    }
  }
  if(sdOK){
    Serial.printf("SD card ready: type=%d size=%llu MB\n",(int)SD.cardType(),
                  (unsigned long long)(SD.cardSize()/(1024ULL*1024ULL)));
    Serial.printf("Photo Clock path: %s; exists=%s\n",photoClockPath.c_str(),
                  SD.exists(photoClockPath.c_str())?"YES":"NO");
  }else{
    Serial.println("SD card unavailable: check CS25 SCK32 MISO35 MOSI33, power and FAT32 format");
  }
  mediaEnsureDirs();
  mediaReadAll();
  peachRestoreCheckpoint();
  peachLogBoot();
  peachLastCheckpoint=millis();
  randomSeed((uint32_t)micros() ^ (uint32_t)analogRead(34));
  bootAnimation();
  renderClock(true);
}
void loop(){
  if(!spriteOK)return;
  handleTouch();
  mediaVideoTick();
  mediaSlideshowTick();
  wifiTick();
  updateMotion();
  updatePet();
  updateOnlineServices();
  peachUpdatePopup(millis());
  gamesUpdate();
  uint32_t ms=millis();
  if(screenMode==SCREEN_STUDY && studyRunning){
    uint32_t elapsed=(ms-studyLastTick)/1000;
    if(elapsed){studyLastTick+=elapsed*1000;
      studyRemaining=elapsed>=studyRemaining?0:studyRemaining-elapsed;
      if(!studyRemaining)studyRunning=false;
    }
  }
  // Periodic checkpoints: every 15 s while studying, every 60 s otherwise.
  // This limits worst-case progress loss without wearing out the SD unnecessarily.
  uint32_t checkpointInterval=studyRunning?15000UL:60000UL;
  if(ms-peachLastCheckpoint>=checkpointInterval){
    peachLastCheckpoint=ms;
    peachSaveCheckpoint();
  }
  if(ms-lastSecond>=25){
    lastSecond=ms;
    if(screenMode==SCREEN_CLOCK)renderClock();
    else if(screenMode==SCREEN_MENU){static uint32_t lastMenu=0;
      if(ms-lastMenu>1000){lastMenu=ms;drawMenu();}}
    else if(screenMode==SCREEN_STUDY || screenMode==SCREEN_ROBOT || screenMode==SCREEN_GAME || screenMode==SCREEN_WEATHER){
      static uint32_t lastApp=0;
      if(ms-lastApp>(screenMode==SCREEN_ROBOT?60:(screenMode==SCREEN_GAME?40:500))){lastApp=ms;drawApp();}
    }
  }
  delay(5);
}
