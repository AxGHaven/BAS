// =============================================================
//  BAS — BUSINESS ATTENDANCE SYSTEM
//  Terminal v2.0  (ESP32-2432S028 "Cheap Yellow Display")
//  Hardware: TFT 320x240 + PN532 NFC + AS608 Fingerprint + DS3231 RTC + SD
//  Comms:    ESP-NOW → ESP32-S3 server
//  Theme:    Tokyo Night Corporate Dark
//  Branding: AxG Haven-Labs
//
//  Built from SAS v7.0 loop architecture — stable, no WDT issues
//  Key changes from previous BAS versions:
//   - NO delay() or vTaskDelay in main loop (root cause of WDT resets)
//   - Attendance wait capped at 2000ms per attempt (WDT safe)
//   - bootComplete flag guards all callbacks during boot
//   - Health check interval raised to 60s (was 30s)
//   - Timers staggered on boot so they dont all fire at once
// =============================================================

#include "config.h"
#include "axg_logo.h"

enum ScanMethod { METHOD_NFC, METHOD_FINGERPRINT };

#define BAS_DEBUG 1
#if BAS_DEBUG
  #define DBG(tag,msg)  Serial.printf("[%7lu][%-8s] %s\n",millis(),tag,String(msg).c_str())
  #define DBG2(tag,k,v) Serial.printf("[%7lu][%-8s] %-22s %s\n",millis(),tag,(String(k)+":").c_str(),String(v).c_str())
#else
  #define DBG(tag,msg)
  #define DBG2(tag,k,v)
#endif

#include <esp_now.h>
#include <esp_wifi.h>
#include <WiFi.h>
#include <TFT_eSPI.h>
#include <Wire.h>
#include <Adafruit_PN532.h>
#include <Adafruit_Fingerprint.h>
#include <RTClib.h>
#include <SD.h>
#include <FS.h>

// ── PINS ─────────────────────────────────────────────────────
#define TFT_BL     21
#define BUZZER_PIN 26
#define SD_CS_PIN  5
#define PN532_IRQ  -1
#define PN532_RESET -1
#define LEDC_BL_FREQ 5000
#define LEDC_BL_BITS 8

Adafruit_PN532       nfc(PN532_IRQ, PN532_RESET);
HardwareSerial       fpSerial(2);
Adafruit_Fingerprint finger(&fpSerial);
RTC_DS3231           rtc;
TFT_eSPI             tft = TFT_eSPI();

// ── BUZZER ───────────────────────────────────────────────────
void buzzTone(uint32_t freq, uint32_t ms){
  if(freq==0){ledcWrite(BUZZER_PIN,0);delay(ms);return;}
  ledcWriteTone(BUZZER_PIN,freq);ledcWrite(BUZZER_PIN,128);delay(ms);ledcWrite(BUZZER_PIN,0);
}

// ── COLORS ───────────────────────────────────────────────────
#define CD_BORDER     0x18C3
#define CD_CYAN       0x07FF
#define CD_CYAN_DIM   0x034A
#define CD_TEXT       0xEF7D
#define CD_TEXT2      0x7BEF
#define CD_TEXT3      0x39D6
#define CD_SUCCESS_BG 0x0240
#define CD_SUCCESS    0x07E6
#define CD_SUCCESS_DIM 0x0363
#define CD_LATE_BG    0x2100
#define CD_LATE       0xFEA0
#define CD_LATE_DIM   0x8400
#define CD_ERROR_BG   0x2800
#define CD_ERROR      0xF000
#define CD_ERROR_DIM  0x8000
#define CD_OFFLINE_BG 0x0810
#define CD_OFFLINE    0x7B9F
#define CD_OFFLINE_DIM 0x390E
#define CD_PURPLE     0xB01F

// ── ESP-NOW PACKETS ──────────────────────────────────────────
#define PKT_ATTENDANCE  0x01
#define PKT_HEARTBEAT   0x02
#define PKT_ENROLL_DONE 0x03
#define PKT_FPMAP_SYNC  0x04
#define PKT_ACK         0x10
#define PKT_ENROLL_START 0x11
#define PKT_RESULT      0x12
#define RES_PRESENT     0x01
#define RES_LATE        0x02
#define RES_TIMEOUT     0x03
#define RES_DENIED      0x04

#pragma pack(push,1)
struct PktAttendance  { uint8_t type,seq; char terminalId[16]; uint8_t method; char token[32],userId[36],timestamp[20]; };
struct PktHeartbeat   { uint8_t type,seq; char terminalId[16]; bool fpOk,nfcOk,sdOk; uint8_t pendingCount; };
struct PktEnrollDone  { uint8_t type,seq; char terminalId[16],userId[36]; uint8_t fpSlot; bool success; char reason[32]; };
struct PktAck         { uint8_t type,seq; };
struct PktFpMapSync   { uint8_t type,seq,slot; char userId[36]; uint8_t total,index; };
struct PktEnrollStart { uint8_t type,seq; char userId[36],name[32]; uint8_t fpSlot; };
struct PktResult      { uint8_t type,seq,status; char name[32],timeStr[10],shift[24],message[48]; };
#pragma pack(pop)

// ── ESPNOW STATE ─────────────────────────────────────────────
void runEnrollmentByCommand(PktEnrollStart cmd);

volatile bool    espnow_ackReceived = false;
volatile uint8_t espnow_ackSeq     = 0;
bool             s3Connected        = false;
bool             bootComplete       = false;
unsigned long    lastHeartbeatSent  = 0;
unsigned long    lastHeartbeatAck   = 0;
volatile bool    pendingResult      = false;
PktResult        lastResult;
volatile bool    pendingEnrollCmd   = false;
PktEnrollStart   pendingEnroll;

static uint8_t seqCounter = 0;
uint8_t nextSeq(){ return ++seqCounter; }

uint8_t     s3Mac[]      = CFG_S3_MAC;
const char* terminalName = CFG_TERMINAL_NAME;

// ── FP SLOT MAP ──────────────────────────────────────────────
#define FP_MAX_SLOTS 127
struct FpSlotEntry { int slot; char userId[36]; };
FpSlotEntry fpSlotMap[FP_MAX_SLOTS];
int         fpSlotMapCount = 0;

String fpGetUserId(int slot){
  for(int i=0;i<fpSlotMapCount;i++) if(fpSlotMap[i].slot==slot) return String(fpSlotMap[i].userId);
  return "";
}
void fpSetSlot(int slot,const char* uid){
  for(int i=0;i<fpSlotMapCount;i++) if(fpSlotMap[i].slot==slot){strncpy(fpSlotMap[i].userId,uid,35);return;}
  if(fpSlotMapCount<FP_MAX_SLOTS){fpSlotMap[fpSlotMapCount].slot=slot;strncpy(fpSlotMap[fpSlotMapCount].userId,uid,35);fpSlotMapCount++;}
}

// ── GENERAL STATE ────────────────────────────────────────────
String _lastTimeHM="",_lastTimeSec="",_lastTimeAP="",_lastDateStr="";
bool   _rightPanelDrawn=false;
String currentShift="",_lastShift="";
String _lastSysTemp="";
bool   _forceSysRedraw=false;
unsigned long _lastSysTempRead=0;
#define SYS_TEMP_INTERVAL 2000UL

unsigned long lastScanTime=0;
bool rtcAvailable=false,nfcAvailable=false,fpAvailable=false;
bool enrollMode=false,isProcessing=false;
unsigned long enrollModeStart=0;

// ── COOLDOWN ─────────────────────────────────────────────────
struct CooldownEntry { uint32_t key; unsigned long lastScan; };
#define MAX_COOLDOWN 64
CooldownEntry cooldownTable[MAX_COOLDOWN];
int cooldownCount=0;

bool isCoolingDown(uint32_t key){
  unsigned long now=millis();
  for(int i=0;i<cooldownCount;i++) if(cooldownTable[i].key==key) return (now-cooldownTable[i].lastScan)<CFG_COOLDOWN_MS;
  return false;
}
void setCooldown(uint32_t key){
  unsigned long now=millis();
  for(int i=0;i<cooldownCount;i++) if(cooldownTable[i].key==key){cooldownTable[i].lastScan=now;return;}
  if(cooldownCount<MAX_COOLDOWN) cooldownTable[cooldownCount++]={key,now};
}
uint32_t nfcHash(const String& s){ uint32_t h=5381; for(char c:s) h=((h<<5)+h)+c; return h; }

// ── SD QUEUE ─────────────────────────────────────────────────
#define OFFLINE_LOG "/offline_taps.csv"
#define TEMP_LOG    "/offline_taps.tmp"
#define EVENT_LOG   "/events.log"
#define MAX_EVENT_BYTES 65536UL

bool sdAvailable=false;
int  pendingTapCount=0;
bool syncInProgress=false;

void drawMainLayout();
void drawHeader();
void drawFooter();
void drawRightPanel(bool force=false);
void drawVerifying(ScanMethod m);
void animateVerifying(ScanMethod m);
void drawSDIcon(int x,int y,int w,int h,uint16_t col,uint16_t fill);
void logEvent(const char* tag,const char* msg);
void showReconnecting();
static String _getTimestamp();

// ── SOUNDS ───────────────────────────────────────────────────
void soundBootOK()   {buzzTone(1047,60);delay(30);buzzTone(1319,60);delay(30);buzzTone(1568,60);delay(30);buzzTone(2093,120);}
void soundBootWarn() {buzzTone(1200,100);delay(60);buzzTone(800,200);}
void soundBootError(){buzzTone(600,200);delay(80);buzzTone(600,200);delay(80);buzzTone(600,300);}
void soundPresent()  {buzzTone(2637,70);delay(40);buzzTone(3136,140);}
void soundLate()     {buzzTone(1760,80);delay(50);buzzTone(2349,100);delay(50);buzzTone(1975,80);}
void soundDenied()   {buzzTone(880,180);delay(60);buzzTone(698,180);delay(60);buzzTone(523,250);}
void soundOffline()  {buzzTone(1760,80);delay(50);buzzTone(2217,120);}
void soundEnrollOK() {buzzTone(1568,70);delay(35);buzzTone(1976,70);delay(35);buzzTone(2637,150);}
void soundEnrollStep(){buzzTone(2093,90);}

// ── EVENT LOG ────────────────────────────────────────────────
void logEvent(const char* tag,const char* msg){
  if(!sdAvailable)return;
  if(SD.exists(EVENT_LOG)){File c=SD.open(EVENT_LOG,FILE_READ);if(c){uint32_t sz=c.size();c.close();if(sz>MAX_EVENT_BYTES)SD.remove(EVENT_LOG);}}
  File f=SD.open(EVENT_LOG,FILE_APPEND);if(!f)return;
  char line[160];snprintf(line,sizeof(line),"%s,%s,%s\n",_getTimestamp().c_str(),tag,msg);
  f.print(line);f.close();
}

// ── SD OFFLINE QUEUE ─────────────────────────────────────────
int sdCountPending(){
  if(!sdAvailable||!SD.exists(OFFLINE_LOG))return 0;
  File f=SD.open(OFFLINE_LOG,FILE_READ);if(!f)return 0;
  int n=0;while(f.available()){String l=f.readStringUntil('\n');l.trim();if(l.length()>5)n++;}
  f.close();return n;
}

void sdQueueTap(String token,String userId,ScanMethod method,String ts){
  if(!sdAvailable)return;
  File f=SD.open(OFFLINE_LOG,FILE_APPEND);if(!f)return;
  char line[160];
  snprintf(line,sizeof(line),"%s,%s,%s,%s,%s",ts.c_str(),token.c_str(),userId.c_str(),method==METHOD_NFC?"nfc":"fingerprint",terminalName);
  f.println(line);f.close();pendingTapCount++;
}

void sdSyncOfflineTaps(){
  if(!sdAvailable||!SD.exists(OFFLINE_LOG)||!s3Connected||syncInProgress||pendingTapCount==0)return;
  syncInProgress=true;
  if(SD.exists(TEMP_LOG))SD.remove(TEMP_LOG);
  File f=SD.open(OFFLINE_LOG,FILE_READ);if(!f){syncInProgress=false;return;}
  int ok=0,fail=0;
  while(f.available()){
    String line=f.readStringUntil('\n');line.trim();if(line.length()<5)continue;
    int c1=line.indexOf(','),c2=line.indexOf(',',c1+1),c3=line.indexOf(',',c2+1),c4=line.indexOf(',',c3+1);
    if(c1<0||c2<0||c3<0){fail++;continue;}
    PktAttendance pkt;memset(&pkt,0,sizeof(pkt));
    pkt.type=PKT_ATTENDANCE;pkt.seq=nextSeq();
    pkt.method=(line.substring(c3+1,c4>0?c4:line.length())=="nfc")?0:1;
    strncpy(pkt.terminalId,terminalName,15);
    strncpy(pkt.token,line.substring(c1+1,c2).c_str(),31);
    strncpy(pkt.userId,line.substring(c2+1,c3).c_str(),35);
    strncpy(pkt.timestamp,line.substring(0,c1).c_str(),19);
    bool sent=false;
    for(int a=0;a<2&&!sent;a++){
      espnow_ackReceived=false;esp_now_send(s3Mac,(uint8_t*)&pkt,sizeof(pkt));
      unsigned long t=millis();while(!espnow_ackReceived&&millis()-t<CFG_ACK_TIMEOUT_MS)delay(5);
      if(espnow_ackReceived&&espnow_ackSeq==pkt.seq)sent=true;
    }
    if(sent)ok++;
    else{File ft=SD.open(TEMP_LOG,FILE_APPEND);if(ft){ft.println(line);ft.close();}fail++;}
    delay(30);
  }
  f.close();SD.remove(OFFLINE_LOG);
  if(SD.exists(TEMP_LOG))SD.rename(TEMP_LOG,OFFLINE_LOG);
  pendingTapCount=sdCountPending();syncInProgress=false;
}

// ── ESP-NOW CALLBACKS ────────────────────────────────────────
void onEspNowSend(const wifi_tx_info_t* info,esp_now_send_status_t status){
  DBG2("ESPNOW","Send",status==ESP_NOW_SEND_SUCCESS?"OK":"FAIL");
}

void onEspNowRecv(const esp_now_recv_info_t* info,const uint8_t* data,int len){
  if(len<1)return;
  uint8_t t=data[0];
  if(!bootComplete&&t!=PKT_ACK)return;
  switch(t){
    case PKT_FPMAP_SYNC:
      if(len>=(int)sizeof(PktFpMapSync)){auto* s=(PktFpMapSync*)data;fpSetSlot(s->slot,s->userId);DBG2("FPMAP","Slot",s->slot);}break;
    case PKT_ACK:
      if(len>=(int)sizeof(PktAck)){auto* a=(PktAck*)data;espnow_ackReceived=true;espnow_ackSeq=a->seq;lastHeartbeatAck=millis();s3Connected=true;}break;
    case PKT_ENROLL_START:
      if(len>=(int)sizeof(PktEnrollStart)){memcpy(&pendingEnroll,data,sizeof(PktEnrollStart));pendingEnrollCmd=true;}break;
    case PKT_RESULT:
      if(len>=(int)sizeof(PktResult)){memcpy(&lastResult,data,sizeof(PktResult));pendingResult=true;lastHeartbeatAck=millis();s3Connected=true;}break;
  }
}

// ── DRAW HELPERS ─────────────────────────────────────────────
void drawThickCircle(int cx,int cy,int r,uint16_t c){tft.drawCircle(cx,cy,r,c);tft.drawCircle(cx,cy,r-1,c);}
void drawCheckmark(int cx,int cy,uint16_t c){for(int t=-1;t<=1;t++){tft.drawLine(cx-13,cy+t,cx-2,cy+11+t,c);tft.drawLine(cx-2,cy+11+t,cx+15,cy-9+t,c);}}
void drawXMark(int cx,int cy,uint16_t c){for(int t=-1;t<=1;t++){tft.drawLine(cx-11,cy-11+t,cx+11,cy+11+t,c);tft.drawLine(cx+11,cy-11+t,cx-11,cy+11+t,c);}}
void drawClockFace(int cx,int cy,uint16_t c){tft.drawCircle(cx,cy,2,c);tft.drawLine(cx,cy,cx,cy-15,c);tft.drawLine(cx,cy,cx+13,cy+7,c);}
void drawNFCIcon(int cx,int cy,uint16_t c){tft.fillCircle(cx,cy,3,c);tft.drawArc(cx,cy,10,8,300,60,c,TFT_BLACK);tft.drawArc(cx,cy,17,14,300,60,c,TFT_BLACK);tft.drawArc(cx,cy,24,21,300,60,c,TFT_BLACK);}
void drawFPIcon(int cx,int cy,uint16_t c){tft.fillCircle(cx,cy-4,3,c);tft.drawArc(cx,cy-4,9,7,200,340,c,TFT_BLACK);tft.drawArc(cx,cy-4,15,13,200,340,c,TFT_BLACK);tft.drawArc(cx,cy-4,21,19,205,335,c,TFT_BLACK);tft.drawArc(cx,cy-4,27,25,210,330,c,TFT_BLACK);}
void drawSDIcon(int x,int y,int w,int h,uint16_t col,uint16_t fill){
  int n=w/4;tft.fillRect(x+n,y,w-n,h,fill);tft.fillRect(x,y+n,n,h-n,fill);
  for(int i=0;i<n;i++)tft.drawFastVLine(x+i,y+(n-i),i,fill);
  tft.drawFastHLine(x+n,y,w-n,col);tft.drawFastVLine(x+w-1,y,h,col);
  tft.drawFastHLine(x,y+h-1,w,col);tft.drawFastVLine(x,y+n,h-n,col);
  tft.drawLine(x,y+n,x+n,y,col);
  int pw=(w-6)/4,py=y+h-4,px0=x+3;
  for(int p=0;p<3;p++)tft.drawFastVLine(px0+p*(pw+2),py,3,col);
}

// ── S3 STATUS ────────────────────────────────────────────────
void drawS3Status(int x,int y){
  tft.fillRect(x,y,34,24,TFT_BLACK);
  if(s3Connected){
    int h[]={5,9,13},bw=4,g=2;
    for(int i=0;i<3;i++){int bx=x+i*(bw+g),bh=h[i],by=y+13-bh;tft.fillRect(bx,by,bw,bh,CD_SUCCESS);}
    tft.fillRect(x+3*(bw+g),y+9,bw,5,CD_BORDER);
  } else {
    int h[]={5,9,13,17},bw=4,g=2;
    for(int i=0;i<4;i++){int bx=x+i*(bw+g),bh=h[i],by=y+17-bh;tft.drawRect(bx,by,bw,bh,CD_ERROR_DIM);}
    tft.drawLine(x+18,y+2,x+24,y+8,CD_ERROR);tft.drawLine(x+24,y+2,x+18,y+8,CD_ERROR);
  }
}
bool _lastS3=false;
void updateS3Status(){if(s3Connected==_lastS3)return;_lastS3=s3Connected;drawS3Status(284,14);}

// ── HEADER ───────────────────────────────────────────────────
void drawHeader(){
  tft.fillRect(0,0,320,44,TFT_BLACK);tft.drawFastHLine(0,44,320,CD_CYAN);tft.fillRect(0,0,3,44,CD_CYAN);
  tft.setTextColor(TFT_WHITE);tft.drawCentreString("BAS",62,6,2);
  tft.setTextColor(CD_CYAN);
  {const char* a="ATTENDANCE";int s=tft.textWidth("A",2)+2,tot=10*s-2,sx=62-tot/2;for(int i=0;i<10;i++){char b[2]={a[i],'\0'};tft.drawString(b,sx+i*s,24,2);}}
  tft.fillRoundRect(128,4,150,36,14,CD_CYAN_DIM);tft.drawRoundRect(128,4,150,36,14,CD_CYAN);
  tft.setTextColor(CD_CYAN);tft.drawCentreString(terminalName,203,10,4);
  drawS3Status(284,14);_lastS3=s3Connected;
}

// ── FOOTER ───────────────────────────────────────────────────
#define FT_CX 135
#define BD_X  246
#define BD_W  70
#define BD_Y  207
#define BD_H  20
#define BD_R  4
#define SD_IX (BD_X+4)
#define SD_IY (BD_Y+3)
#define SD_IW 14
#define SD_IH 14

void drawFooter(){
  tft.fillRect(0,196,320,44,TFT_BLACK);tft.drawFastHLine(0,196,320,CD_BORDER);tft.fillRect(0,196,3,44,CD_CYAN);
  if(!s3Connected){
    tft.fillRoundRect(6,200,184,34,5,CD_ERROR_BG);tft.drawRoundRect(6,200,184,34,5,CD_ERROR);
    tft.setTextColor(CD_ERROR);tft.drawCentreString("S3 NOT REACHABLE",98,207,1);
    tft.setTextColor(CD_TEXT3);tft.drawCentreString("OFFLINE  —  TAPS QUEUED",98,221,1);
  } else if(sdAvailable&&pendingTapCount>0){
    tft.fillRoundRect(6,200,184,34,5,CD_OFFLINE_BG);tft.drawRoundRect(6,200,184,34,5,CD_OFFLINE);
    tft.setTextColor(CD_OFFLINE);tft.drawCentreString(String(pendingTapCount)+" PENDING SYNC",98,212,2);
  } else {
    tft.fillCircle(20,218,5,CD_CYAN);
    tft.setTextColor(TFT_WHITE);tft.drawCentreString("TAP  TO  MARK  ATTENDANCE",FT_CX,205,2);
    tft.setTextColor(CD_PURPLE);tft.drawCentreString("NFC  CARD  OR  FINGERPRINT",FT_CX,224,1);
  }
  if(sdAvailable){
    tft.fillRoundRect(BD_X,BD_Y,BD_W,BD_H,BD_R,TFT_BLACK);tft.drawRoundRect(BD_X,BD_Y,BD_W,BD_H,BD_R,CD_BORDER);
    drawSDIcon(SD_IX,SD_IY,SD_IW,SD_IH,CD_SUCCESS,TFT_BLACK);
    tft.setTextColor(CD_TEXT3);tft.drawString("SD OK",SD_IX+SD_IW+4,BD_Y+6,1);
  } else {
    tft.fillRoundRect(BD_X,BD_Y,BD_W,BD_H,BD_R,CD_ERROR_BG);tft.drawRoundRect(BD_X,BD_Y,BD_W,BD_H,BD_R,CD_ERROR);
    drawSDIcon(SD_IX,SD_IY,SD_IW,SD_IH,CD_ERROR,CD_ERROR_BG);
    tft.drawLine(SD_IX+2,SD_IY+2,SD_IX+SD_IW-2,SD_IY+SD_IH-2,CD_ERROR);
    tft.drawLine(SD_IX+SD_IW-2,SD_IY+2,SD_IX+2,SD_IY+SD_IH-2,CD_ERROR);
    tft.setTextColor(CD_ERROR);tft.drawString("NO SD",SD_IX+SD_IW+4,BD_Y+6,1);
  }
}

// ── MAIN LAYOUT ──────────────────────────────────────────────
void drawMainLayout(){
  tft.fillScreen(TFT_BLACK);
  _rightPanelDrawn=false;_lastTimeHM="";_lastTimeSec="";_lastTimeAP="";_lastDateStr="";
  _lastSysTemp="";_forceSysRedraw=true;
  drawHeader();drawFooter();
}

// ── RIGHT PANEL ──────────────────────────────────────────────
void drawRightPanel(bool force){
  if(!force&&currentShift==_lastShift&&_rightPanelDrawn)return;
  _lastShift=currentShift;_rightPanelDrawn=true;
  tft.fillRect(161,45,159,151,TFT_BLACK);int rx=166;
  tft.setTextColor(CD_TEXT3);tft.drawString("SHIFT",rx,50,1);tft.drawFastHLine(rx,60,150,CD_BORDER);
  if(currentShift.length()==0){tft.setTextColor(CD_CYAN_DIM);tft.drawString("NO SHIFT SET",rx,65,1);}
  else{tft.setTextColor(CD_TEXT);tft.drawString(currentShift.substring(0,18),rx,65,2);}
  tft.setTextColor(CD_TEXT3);tft.drawString("S3 LINK",rx,120,1);tft.drawFastHLine(rx,130,150,CD_BORDER);
  if(s3Connected){tft.setTextColor(CD_SUCCESS);tft.drawString("ONLINE",rx,135,2);}
  else{tft.setTextColor(CD_ERROR);tft.drawString("OFFLINE",rx,135,2);}
  tft.setTextColor(CD_TEXT3);tft.drawString("QUEUE",rx,165,1);tft.drawFastHLine(rx,175,150,CD_BORDER);
  tft.setTextColor(pendingTapCount>0?CD_LATE:CD_TEXT3);tft.drawString(String(pendingTapCount)+" pending",rx,180,1);
}

// ── CLOCK ────────────────────────────────────────────────────
#define PILL_Y    46
#define PILL_H    22
#define PILL_R    5
#define CLOCK_TOP 76

void updateSysTemp(bool force){
  if(!rtcAvailable)return;
  unsigned long now=millis();if(!force&&(now-_lastSysTempRead<SYS_TEMP_INTERVAL))return;
  _lastSysTempRead=now;float temp=rtc.getTemperature();char tbuf[8];dtostrf(temp,4,1,tbuf);
  String nt=String(tbuf)+"\xf7""C";if(nt==_lastSysTemp&&!force)return;_lastSysTemp=nt;
  tft.fillRect(54,PILL_Y,104,PILL_H+2,TFT_BLACK);
  tft.fillRoundRect(54,PILL_Y,102,PILL_H,PILL_R,CD_CYAN_DIM);tft.drawRoundRect(54,PILL_Y,102,PILL_H,PILL_R,CD_CYAN);
  tft.setTextColor(TFT_WHITE);tft.drawCentreString("SYS "+nt,105,PILL_Y+4,2);
}

void updateClock(){
  struct tm ti;bool ok=false;
  if(rtcAvailable){DateTime n=rtc.now();ti.tm_year=n.year()-1900;ti.tm_mon=n.month()-1;ti.tm_mday=n.day();ti.tm_hour=n.hour();ti.tm_min=n.minute();ti.tm_sec=n.second();ok=true;}
  if(!ok){
    if(_lastTimeHM!="SYNC"){tft.fillRect(0,45,160,151,TFT_BLACK);tft.setTextColor(CD_TEXT2);tft.drawCentreString("NO RTC",80,100,2);_lastTimeHM="SYNC";}
    drawRightPanel();drawFooter();return;
  }
  char tS[6],sS[3],ap[3],dS[20];
  strftime(tS,6,"%I:%M",&ti);strftime(sS,3,"%S",&ti);strftime(ap,3,"%p",&ti);strftime(dS,20,"%a, %b %d",&ti);
  String nHM=String(tS),nSec=String(sS),nAP=String(ap),nDate=String(dS);
  const int CB=58;
  if(nAP!=_lastTimeAP){tft.fillRect(4,PILL_Y,50,PILL_H+2,TFT_BLACK);tft.fillRoundRect(4,PILL_Y,46,PILL_H,PILL_R,CD_CYAN_DIM);tft.drawRoundRect(4,PILL_Y,46,PILL_H,PILL_R,CD_CYAN);tft.setTextColor(TFT_WHITE);tft.drawCentreString(ap,27,PILL_Y+4,2);_lastTimeAP=nAP;}
  updateSysTemp(_forceSysRedraw);_forceSysRedraw=false;
  if(nHM!=_lastTimeHM){tft.fillRect(3,CLOCK_TOP,158,56,TFT_BLACK);tft.setTextColor(TFT_WHITE);tft.drawString(tS,5,CLOCK_TOP,7);_lastTimeHM=nHM;tft.drawFastVLine(160,45,151,CD_BORDER);}
  if(nSec!=_lastTimeSec){tft.fillRect(3,CB+84,88,26,TFT_BLACK);tft.setTextColor(CD_CYAN);tft.drawString(sS,8,CB+86,4);int sw=tft.textWidth(sS,4);tft.setTextColor(CD_TEXT3);tft.drawString("SEC",8+sw+3,CB+97,1);_lastTimeSec=nSec;tft.drawFastVLine(160,45,151,CD_BORDER);}
  if(nDate!=_lastDateStr){tft.fillRect(3,CB+114,88,22,TFT_BLACK);tft.setTextColor(CD_CYAN);tft.drawString(nDate,5,CB+118,2);_lastDateStr=nDate;}
  tft.drawFastVLine(160,45,151,CD_BORDER);
  drawRightPanel();updateS3Status();
  static int _lp=-1;if(pendingTapCount!=_lp){_lp=pendingTapCount;drawFooter();}
}

// ── RESULT SCREENS ───────────────────────────────────────────
void drawVerifying(ScanMethod method){
  tft.fillScreen(TFT_BLACK);drawHeader();
  uint16_t acc=(method==METHOD_NFC)?CD_CYAN:CD_OFFLINE,acd=(method==METHOD_NFC)?CD_CYAN_DIM:CD_OFFLINE_DIM;
  tft.fillRoundRect(12,50,296,142,8,TFT_BLACK);tft.drawRoundRect(12,50,296,142,8,acc);tft.fillRoundRect(12,50,296,5,4,acc);
  tft.fillRoundRect(20,58,(method==METHOD_NFC?38:94),14,4,acd);tft.setTextColor(acc);tft.drawString(method==METHOD_NFC?"NFC":"FINGERPRINT",25,60,1);
  int cx=76,cy=126;
  tft.drawCircle(cx,cy,38,CD_BORDER);tft.drawCircle(cx,cy,37,CD_BORDER);tft.fillCircle(cx,cy,30,TFT_BLACK);tft.drawCircle(cx,cy,30,acd);
  if(method==METHOD_NFC)drawNFCIcon(cx,cy,acc);else drawFPIcon(cx,cy+4,acc);
  int tx=130;tft.setTextColor(TFT_WHITE);
  tft.drawString(method==METHOD_NFC?"NFC":"FINGER",tx,76,4);tft.drawString("DETECTED",tx,106,2);
  tft.setTextColor(CD_TEXT2);tft.drawString("SENDING TO SERVER...",tx,130,1);tft.drawString("PLEASE WAIT",tx,144,1);
  tft.fillRect(tx,158,160,4,CD_BORDER);tft.setTextColor(CD_TEXT3);
  tft.drawString(sdAvailable?(pendingTapCount>0?"SD: "+String(pendingTapCount)+" Q":"SD READY"):"NO SD",tx,172,1);
  tft.fillRect(0,196,320,44,TFT_BLACK);tft.drawFastHLine(0,196,320,acc);tft.fillRect(0,196,3,44,acc);
  tft.setTextColor(acd);tft.drawCentreString(method==METHOD_NFC?"NFC SCAN IN PROGRESS":"FINGERPRINT SCAN IN PROGRESS",164,210,1);
  tft.setTextColor(CD_TEXT3);tft.drawCentreString("DO NOT REMOVE CARD / FINGER",164,226,1);
}

void animateVerifying(ScanMethod method){
  uint16_t acc=(method==METHOD_NFC)?CD_CYAN:CD_OFFLINE,acd=(method==METHOD_NFC)?CD_CYAN_DIM:CD_OFFLINE_DIM;
  int cx=76,cy=126,tx=130;const int BX=tx,BY=158,BW=160,BH=4;
  for(int f=0;f<20;f++){
    tft.drawArc(cx,cy,38,33,0,(f+1)*18,acc,TFT_BLACK);tft.drawArc(cx,cy,38,33,(f+1)*18,360,acd,TFT_BLACK);
    tft.fillRect(BX,BY,BW,BH,CD_BORDER);tft.fillRect(BX,BY,(f+1)*8,BH,acc);
    tft.fillRect(250,172,50,8,TFT_BLACK);tft.setTextColor(acd);
    String dots="";for(int d=0;d<(f/5)+1&&d<4;d++)dots+=".";tft.drawString(dots,250,172,1);
    delay(30);
  }
  tft.fillRect(BX,BY,BW,BH,acc);
}

void showResult(String name,String status,String sub,String timeStr,ScanMethod method){
  bool denied=status.equalsIgnoreCase("DENIED"),late=status.equalsIgnoreCase("Late");
  uint16_t col,cdim,cbg;
  if(denied){col=CD_ERROR;cdim=CD_ERROR_DIM;cbg=CD_ERROR_BG;tft.fillScreen(CD_ERROR_BG);}
  else if(late){col=CD_LATE;cdim=CD_LATE_DIM;cbg=CD_LATE_BG;tft.fillScreen(CD_LATE_BG);}
  else{col=CD_SUCCESS;cdim=CD_SUCCESS_DIM;cbg=CD_SUCCESS_BG;tft.fillScreen(CD_SUCCESS_BG);}
  tft.fillRect(0,0,320,36,TFT_BLACK);tft.drawFastHLine(0,36,320,col);tft.fillRect(0,0,4,36,col);
  tft.fillRoundRect(90,8,140,20,10,col);tft.setTextColor(TFT_BLACK);
  if(denied)tft.drawCentreString("X  ACCESS DENIED",160,13,2);
  else if(late)tft.drawCentreString("!  LATE",160,13,2);
  else tft.drawCentreString("V  PRESENT",160,13,2);
  tft.setTextColor(cdim);tft.drawString(method==METHOD_NFC?"NFC":"FP",276,13,1);
  tft.fillRect(0,164,320,76,TFT_BLACK);tft.drawFastHLine(0,164,320,CD_BORDER);tft.fillRect(0,164,4,76,col);
  if(!denied){tft.setTextColor(col);tft.drawCentreString("ATTENDANCE RECORDED",164,178,1);tft.setTextColor(CD_TEXT2);tft.drawCentreString("HAVE A GREAT DAY!",164,192,1);}
  if(denied){
    int cx=160,cy=82;tft.fillCircle(cx,cy,34,cbg);drawThickCircle(cx,cy,34,col);tft.fillCircle(cx,cy,30,cbg);drawXMark(cx,cy,col);
    tft.setTextColor(TFT_WHITE);tft.drawCentreString(name.length()>16?name.substring(0,16):name,160,122,2);
    tft.drawFastHLine(20,138,280,CD_BORDER);tft.setTextColor(CD_TEXT2);tft.drawCentreString("REASON",160,141,1);
    tft.setTextColor(CD_ERROR);tft.drawCentreString(sub.length()>28?sub.substring(0,28):sub,160,151,1);
  } else {
    int cx=70,cy=100;tft.fillCircle(cx,cy,40,cbg);drawThickCircle(cx,cy,40,col);tft.fillCircle(cx,cy,36,cbg);
    if(late)drawClockFace(cx,cy,col);else drawCheckmark(cx,cy,col);
    int rx=128;tft.setTextColor(TFT_WHITE);tft.drawString(name.length()>16?name.substring(0,16):name,rx,46,2);
    tft.drawFastHLine(rx,80,186,CD_BORDER);tft.setTextColor(CD_TEXT2);tft.drawString("SHIFT",rx,84,1);
    tft.setTextColor(CD_TEXT);tft.drawString(sub.length()>20?sub.substring(0,20):sub,rx,96,1);
    tft.drawFastHLine(rx,110,186,CD_BORDER);tft.setTextColor(CD_TEXT2);tft.drawString("TIME",rx,114,1);
    tft.setTextColor(col);tft.drawString(timeStr,rx,126,2);
  }
  if(denied)soundDenied();else if(late)soundLate();else soundPresent();
  tft.fillRect(0,234,320,6,CD_BORDER);
  int step=denied?8:3,dly=denied?12:38;
  for(int i=320;i>=0;i-=step){tft.fillRect(0,234,i,6,col);delay(dly);}
}

void showOfflineSaved(){
  tft.fillScreen(CD_OFFLINE_BG);tft.fillRect(0,0,320,36,TFT_BLACK);tft.drawFastHLine(0,36,320,CD_OFFLINE);tft.fillRect(0,0,4,36,CD_OFFLINE);
  tft.fillRoundRect(80,8,160,20,10,CD_OFFLINE);tft.setTextColor(TFT_WHITE);tft.drawCentreString("SAVED OFFLINE",160,13,2);
  tft.setTextColor(CD_OFFLINE);tft.drawString("TAP SAVED",154,68,2);
  tft.setTextColor(CD_TEXT2);tft.drawString("WILL SYNC WHEN S3 IS BACK",154,96,1);
  tft.setTextColor(CD_OFFLINE);tft.drawString(String(pendingTapCount)+" TAP(S) QUEUED",154,112,1);
  soundOffline();tft.fillRect(0,234,320,6,CD_BORDER);
  for(int i=320;i>=0;i-=3){tft.fillRect(0,234,i,6,CD_OFFLINE);delay(38);}
}

void showReconnecting(){
  tft.fillRect(0,45,320,151,TFT_BLACK);tft.setTextColor(CD_ERROR);tft.drawCentreString("S3 OFFLINE",160,90,4);
  tft.setTextColor(CD_TEXT2);tft.drawCentreString(rtcAvailable?"RUNNING ON RTC — TAPS QUEUED":"NO RTC — CHECK HARDWARE",160,130,1);
  tft.fillRect(60,154,200,3,CD_BORDER);
}

// ── TIMESTAMP ────────────────────────────────────────────────
static String _getTimestamp(){
  if(!rtcAvailable)return "0000-00-00 00:00:00";
  DateTime n=rtc.now();char b[20];
  sprintf(b,"%04d-%02d-%02d %02d:%02d:%02d",n.year(),n.month(),n.day(),n.hour(),n.minute(),n.second());
  return String(b);
}

// ── ATTENDANCE VIA ESP-NOW ───────────────────────────────────
void _doAttendanceEspNow(String token,String userId,ScanMethod method){
  PktAttendance pkt;memset(&pkt,0,sizeof(pkt));
  pkt.type=PKT_ATTENDANCE;pkt.seq=nextSeq();pkt.method=(method==METHOD_NFC)?0:1;
  strncpy(pkt.terminalId,terminalName,15);strncpy(pkt.token,token.c_str(),31);
  strncpy(pkt.userId,userId.c_str(),35);strncpy(pkt.timestamp,_getTimestamp().c_str(),19);

  pendingResult=false;bool gotResult=false;

  for(int attempt=0;attempt<CFG_SEND_RETRIES&&!gotResult;attempt++){
    espnow_ackReceived=false;esp_now_send(s3Mac,(uint8_t*)&pkt,sizeof(pkt));
    // Cap at 2000ms per attempt — well within WDT window
    unsigned long t=millis();
    while(!pendingResult&&millis()-t<2000) delay(5);
    if(pendingResult){gotResult=true;s3Connected=true;}
  }

  if(gotResult){
    currentShift=String(lastResult.shift);_rightPanelDrawn=false;
    String st;
    switch(lastResult.status){case RES_PRESENT:st="Present";break;case RES_LATE:st="Late";break;default:st="DENIED";}
    showResult(String(lastResult.name),st,String(lastResult.shift),String(lastResult.timeStr),method);
  } else {
    s3Connected=false;sdQueueTap(token,userId,method,_getTimestamp());showOfflineSaved();
  }
}

void processAttendance(String token,String userId,ScanMethod method){
  if(isProcessing)return;
  isProcessing=true;lastScanTime=millis();
  drawVerifying(method);animateVerifying(method);
  _doAttendanceEspNow(token,userId,method);
  _forceSysRedraw=true;_rightPanelDrawn=false;isProcessing=false;
  drawMainLayout();
}

// ── NFC READ ─────────────────────────────────────────────────
String readNFC(){
  if(!nfcAvailable)return "";
  uint8_t uid[7],uidLen;
  if(!nfc.readPassiveTargetID(PN532_MIFARE_ISO14443A,uid,&uidLen,50))return "";
  char uidBuf[15]={0};for(uint8_t i=0;i<uidLen;i++)sprintf(uidBuf+i*2,"%02X",uid[i]);
  String uidStr=String(uidBuf);
  char result[80]={0};int resultLen=0;bool ntag_ok=false;
  for(uint8_t page=4;page<20;page++){
    uint8_t pd[4];if(!nfc.ntag2xx_ReadPage(page,pd))break;ntag_ok=true;
    bool done=false;for(int i=0;i<4;i++){if(pd[i]==0x00||pd[i]==0xFE){done=true;break;}if(pd[i]>=0x20&&pd[i]<=0x7E&&resultLen<(int)sizeof(result)-1)result[resultLen++]=(char)pd[i];}
    if(done)break;
  }
  if(ntag_ok){
    while(resultLen>0&&result[resultLen-1]==' ')resultLen--;result[resultLen]='\0';
    const char* ni=strstr(result,"nfc_");if(ni){String t=String(ni);t.trim();return t;}
    if(resultLen>0)return String(result);
  }
  uint8_t keya[6]={0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
  if(nfc.mifareclassic_AuthenticateBlock(uid,uidLen,4,0,keya)){
    char mr[80]={0};int ml=0;
    for(uint8_t block=4;block<=6;block++){if(block==7)break;uint8_t bd[16];memset(bd,0,16);
      if(nfc.mifareclassic_ReadDataBlock(block,bd)){bool done=false;for(int i=0;i<16;i++){if(bd[i]==0x00){done=true;break;}if(bd[i]>=0x20&&bd[i]<=0x7E&&ml<(int)sizeof(mr)-1)mr[ml++]=(char)bd[i];}if(done)break;}}
    while(ml>0&&mr[ml-1]==' ')ml--;mr[ml]='\0';
    const char* ni=strstr(mr,"nfc_");if(ni){String t=String(ni);t.trim();return t;}
  }
  return uidStr;
}

// ── FINGERPRINT ──────────────────────────────────────────────
int doFingerprintSearch(){
  if(finger.image2Tz()!=FINGERPRINT_OK)return -2;
  int p=finger.fingerSearch();
  if(p==FINGERPRINT_OK){if(finger.confidence<40)return -4;return finger.fingerID;}
  if(p==FINGERPRINT_NOTFOUND)return -1;return -3;
}

// ── ENROLLMENT ───────────────────────────────────────────────
void drawEnrollHeader(){
  tft.fillRect(0,0,320,44,TFT_BLACK);tft.drawFastHLine(0,44,320,CD_LATE);tft.fillRect(0,0,3,44,CD_LATE);
  tft.setTextColor(CD_LATE);tft.drawCentreString("ENROLLMENT MODE",160,14,2);
  tft.setTextColor(CD_TEXT3);tft.drawString("OUT: "+String(max(0,(int)((CFG_ENROLL_TIMEOUT_MS-(millis()-enrollModeStart))/1000)))+"s",252,28,1);
}

void drawEnrollPlaceFinger(String name,int step){
  tft.fillScreen(TFT_BLACK);drawEnrollHeader();
  int cx=160,cy=108;uint16_t sc=(step==1)?CD_CYAN:CD_SUCCESS;
  tft.drawCircle(cx,cy,42,sc);tft.drawCircle(cx,cy,41,sc);tft.drawCircle(cx,cy,40,TFT_BLACK);drawFPIcon(cx,cy,sc);
  tft.setTextColor(CD_TEXT);tft.drawCentreString(name.length()>18?name.substring(0,18):name,160,160,2);
  tft.setTextColor(sc);tft.drawCentreString(step==1?"PLACE FINGER ON SENSOR":"PLACE FINGER AGAIN",160,178,1);
  tft.fillCircle(146,192,5,sc);if(step==2)tft.fillCircle(166,192,5,sc);else tft.drawCircle(166,192,5,CD_BORDER);
  tft.fillRect(0,206,320,34,TFT_BLACK);tft.drawFastHLine(0,206,320,sc);tft.fillRect(0,206,4,34,sc);
  tft.setTextColor(CD_TEXT2);tft.drawCentreString("KEEP FINGER STILL UNTIL BEEP",160,218,1);
}

void drawEnrollSuccess(String name,int fpId){
  tft.fillScreen(CD_SUCCESS_BG);tft.fillRect(0,0,320,36,TFT_BLACK);tft.drawFastHLine(0,36,320,CD_SUCCESS);tft.fillRect(0,0,4,36,CD_SUCCESS);
  tft.fillRoundRect(90,8,140,20,10,CD_SUCCESS);tft.setTextColor(TFT_BLACK);tft.drawCentreString("V  ENROLLED",160,13,2);
  int cx=70,cy=118;tft.fillCircle(cx,cy,40,CD_SUCCESS_BG);drawThickCircle(cx,cy,40,CD_SUCCESS);tft.fillCircle(cx,cy,36,CD_SUCCESS_BG);drawCheckmark(cx,cy,CD_SUCCESS);
  tft.setTextColor(TFT_WHITE);tft.drawString(name.length()>16?name.substring(0,16):name,128,52,2);
  tft.drawFastHLine(128,78,186,CD_BORDER);tft.setTextColor(CD_TEXT2);tft.drawString("FINGER SLOT",128,82,1);
  tft.setTextColor(CD_SUCCESS);tft.drawString("ID #"+String(fpId),128,94,2);soundEnrollOK();delay(2000);
}

void drawEnrollFailed(String reason){
  tft.fillScreen(CD_ERROR_BG);tft.fillRect(0,0,320,36,TFT_BLACK);tft.drawFastHLine(0,36,320,CD_ERROR);tft.fillRect(0,0,4,36,CD_ERROR);
  tft.fillRoundRect(90,8,140,20,10,CD_ERROR);tft.setTextColor(TFT_WHITE);tft.drawCentreString("X  FAILED",160,13,2);
  tft.setTextColor(CD_ERROR);tft.drawCentreString(reason,160,120,2);soundDenied();delay(2000);
}

void runEnrollmentByCommand(PktEnrollStart cmd){
  String userId=String(cmd.userId),name=String(cmd.name);int fpId=cmd.fpSlot;
  if(fpId<1||fpId>127){drawEnrollFailed("INVALID SLOT");drawMainLayout();return;}
  drawEnrollPlaceFinger(name,1);
  int p=-1;unsigned long t=millis();
  while(millis()-t<20000){p=finger.getImage();if(p==FINGERPRINT_OK)break;if(p==FINGERPRINT_NOFINGER){delay(80);continue;}drawEnrollFailed("SENSOR ERROR");drawMainLayout();return;}
  if(p!=FINGERPRINT_OK){drawEnrollFailed("TIMEOUT S1");drawMainLayout();return;}
  if(finger.image2Tz(1)!=FINGERPRINT_OK){drawEnrollFailed("CAPTURE FAIL");drawMainLayout();return;}
  tft.setTextColor(CD_SUCCESS);tft.drawCentreString("FIRST SCAN OK — REMOVE FINGER",160,196,1);
  soundEnrollStep();delay(2000);while(finger.getImage()!=FINGERPRINT_NOFINGER)delay(80);
  drawEnrollPlaceFinger(name,2);
  p=-1;t=millis();
  while(millis()-t<20000){p=finger.getImage();if(p==FINGERPRINT_OK)break;if(p==FINGERPRINT_NOFINGER){delay(80);continue;}drawEnrollFailed("SENSOR ERROR");drawMainLayout();return;}
  if(p!=FINGERPRINT_OK){drawEnrollFailed("TIMEOUT S2");drawMainLayout();return;}
  if(finger.image2Tz(2)!=FINGERPRINT_OK){drawEnrollFailed("CAPTURE FAIL");drawMainLayout();return;}
  if(finger.createModel()!=FINGERPRINT_OK){drawEnrollFailed("MISMATCH");drawMainLayout();return;}
  if(finger.storeModel(fpId)!=FINGERPRINT_OK){drawEnrollFailed("STORE FAIL");drawMainLayout();return;}
  fpSetSlot(fpId,userId.c_str());
  PktEnrollDone done;memset(&done,0,sizeof(done));
  done.type=PKT_ENROLL_DONE;done.seq=nextSeq();done.fpSlot=(uint8_t)fpId;done.success=true;
  strncpy(done.terminalId,terminalName,15);strncpy(done.userId,userId.c_str(),35);
  esp_now_send(s3Mac,(uint8_t*)&done,sizeof(done));
  drawEnrollSuccess(name,fpId);enrollMode=false;drawMainLayout();
}

// ── HEARTBEAT ────────────────────────────────────────────────
void sendHeartbeat(){
  PktHeartbeat hb;memset(&hb,0,sizeof(hb));
  hb.type=PKT_HEARTBEAT;hb.seq=nextSeq();hb.fpOk=fpAvailable;hb.nfcOk=nfcAvailable;
  hb.sdOk=sdAvailable;hb.pendingCount=(uint8_t)min(pendingTapCount,255);
  strncpy(hb.terminalId,terminalName,15);
  espnow_ackReceived=false;esp_now_send(s3Mac,(uint8_t*)&hb,sizeof(hb));
  // Wait max 1.5s — safe for WDT
  unsigned long t=millis();while(!espnow_ackReceived&&millis()-t<CFG_ACK_TIMEOUT_MS)delay(5);
  if(espnow_ackReceived){
    if(!s3Connected){s3Connected=true;if(sdAvailable&&pendingTapCount>0)sdSyncOfflineTaps();if(bootComplete)drawMainLayout();}
    lastHeartbeatAck=millis();
  } else {
    if(s3Connected){s3Connected=false;showReconnecting();updateS3Status();drawFooter();}
  }
  lastHeartbeatSent=millis();
}

// ── HEALTH CHECK ─────────────────────────────────────────────
unsigned long lastHealthCheck=0;
#define HEALTH_INTERVAL_MS 60000UL

void runHealthCheck(){
  if(!nfcAvailable){Wire.end();delay(50);Wire.begin(27,22);nfc.begin();uint32_t fw=nfc.getFirmwareVersion();nfcAvailable=(fw!=0);if(nfcAvailable)nfc.SAMConfig();}
  if(!fpAvailable){fpSerial.end();delay(100);fpSerial.begin(57600,SERIAL_8N1,16,17);delay(100);fpAvailable=finger.verifyPassword();}
}

// ── BOOT SPLASH ──────────────────────────────────────────────
static uint16_t _lerpC(uint16_t a,uint16_t b,uint8_t t){
  uint8_t ar=(a>>11)&0x1F,ag=(a>>5)&0x3F,ab=a&0x1F,br=(b>>11)&0x1F,bg=(b>>5)&0x3F,bb=b&0x1F;
  uint8_t nr=ar+(((int)(br-ar)*t)>>8),ng=ag+(((int)(bg-ag)*t)>>8),nb=ab+(((int)(bb-ab)*t)>>8);
  return (uint16_t)(nr<<11)|(ng<<5)|nb;
}

void animBootBarV2(int pct,uint16_t col){
  const int BX=6,BY=229,BW=308,BH=9,SEGS=8,segW=BW/SEGS,gap=2;
  int filled=(int)(SEGS*pct/100.0f);
  for(int s=0;s<SEGS;s++){int sx=BX+s*(segW+gap);
    if(s<filled){uint16_t sc=_lerpC(CD_CYAN_DIM,col,(uint8_t)(s*32+40));tft.fillRoundRect(sx,BY,segW,BH,2,sc);tft.drawFastHLine(sx+1,BY,segW-2,0xFFFF);}
    else{tft.fillRoundRect(sx,BY,segW,BH,2,0x0841);tft.drawRoundRect(sx,BY,segW,BH,2,CD_BORDER);}
  }
  tft.fillRect(130,BY-12,60,10,TFT_BLACK);tft.setTextColor(pct>50?col:CD_TEXT3);tft.drawCentreString(String(pct)+"%",160,BY-12,1);
}

void drawBootRow(int rowY,int icon,String label,String status,uint16_t sc){
  tft.fillRect(4,rowY,312,17,TFT_BLACK);tft.fillRect(4,rowY,3,17,sc);tft.drawFastVLine(7,rowY,17,_lerpC(sc,TFT_BLACK,160));
  int ix=18,iy=rowY+8;
  switch(icon){
    case 0:tft.drawRect(ix-5,iy-5,10,10,sc);break;
    case 1:tft.drawCircle(ix,iy,5,sc);tft.drawLine(ix,iy,ix,iy-3,sc);tft.drawLine(ix,iy,ix+3,iy+2,sc);break;
    case 2:tft.fillCircle(ix,iy,2,sc);tft.drawArc(ix,iy,6,4,300,60,sc,TFT_BLACK);tft.drawArc(ix,iy,10,8,300,60,sc,TFT_BLACK);break;
    case 3:tft.fillCircle(ix,iy-1,2,sc);tft.drawArc(ix,iy-1,6,4,200,340,sc,TFT_BLACK);tft.drawArc(ix,iy-1,10,8,200,340,sc,TFT_BLACK);break;
    case 7:tft.fillRect(ix-5,iy-3,5,6,sc);tft.fillTriangle(ix,iy-5,ix,iy+5,ix+6,iy,sc);break;
  }
  tft.setTextColor(CD_TEXT2);tft.drawString(label,30,rowY+4,1);
  tft.setTextColor(sc);tft.drawRightString(status,314,rowY+4,1);
  tft.drawFastHLine(4,rowY+16,312,CD_BORDER);
}

void drawBootSplash(){
  tft.fillScreen(TFT_BLACK);
  tft.fillRect(0,0,3,240,CD_CYAN);tft.fillRect(317,0,3,240,CD_CYAN_DIM);
  tft.drawFastHLine(4,0,316,CD_CYAN);tft.drawFastHLine(4,239,316,CD_CYAN);
  tft.pushImage(9,4,AXG_LOGO_W,AXG_LOGO_H,(uint16_t*)axg_logo);
  tft.drawFastVLine(166,4,110,CD_BORDER);
  tft.fillRoundRect(172,6,142,22,5,CD_CYAN_DIM);tft.drawRoundRect(172,6,142,22,5,CD_CYAN);
  tft.setTextColor(CD_CYAN);tft.drawCentreString("BAS — BUSINESS ATTENDANCE",243,11,2);
  tft.setTextColor(CD_TEXT3);tft.drawCentreString("SYSTEM",243,32,1);
  tft.fillRoundRect(172,42,66,16,4,CD_BORDER);tft.drawRoundRect(172,42,66,16,4,CD_CYAN_DIM);
  tft.setTextColor(CD_TEXT3);tft.drawCentreString("FW " CFG_FW_VERSION,205,46,1);
  tft.fillRoundRect(172,62,142,20,5,CD_CYAN_DIM);tft.drawRoundRect(172,62,142,20,5,CD_CYAN);
  tft.setTextColor(TFT_WHITE);tft.drawCentreString(terminalName,243,67,2);
  tft.setTextColor(CD_TEXT3);tft.drawCentreString(CFG_MAKER_BRAND,243,86,1);
  tft.drawFastHLine(4,97,316,CD_BORDER);tft.drawFastHLine(4,101,316,CD_BORDER);
  tft.setTextColor(CD_TEXT3);tft.drawString("INITIALIZING HARDWARE...",8,104,1);
}

// ── SETUP ────────────────────────────────────────────────────
void setup(){
  ledcAttach(TFT_BL,LEDC_BL_FREQ,LEDC_BL_BITS);ledcWrite(TFT_BL,255);
  ledcAttach(BUZZER_PIN,2000,LEDC_BL_BITS);
  fpSerial.begin(57600,SERIAL_8N1,16,17);
  Serial.begin(115200);delay(200);
  Serial.println("\n========================================");
  Serial.println("  BAS TERMINAL " CFG_FW_VERSION " — " CFG_MAKER_BRAND);
  Serial.println("========================================");

  tft.init();tft.setRotation(4);tft.invertDisplay(true);tft.fillScreen(TFT_BLACK);
  drawBootSplash();delay(500);

  // SD
  drawBootRow(113,0,"SD CARD","CHECKING...",CD_TEXT3);animBootBarV2(10,CD_CYAN_DIM);
  for(int i=0;i<5&&!sdAvailable;i++){if(i)delay(400);if(SD.begin(SD_CS_PIN))sdAvailable=true;}
  if(sdAvailable){pendingTapCount=sdCountPending();drawBootRow(113,0,"SD CARD","READY ("+String(pendingTapCount)+" Q)",CD_SUCCESS);}
  else drawBootRow(113,0,"SD CARD","NOT DETECTED",CD_LATE);
  animBootBarV2(15,CD_CYAN);delay(60);

  // RTC
  Wire.begin(27,22);
  drawBootRow(130,1,"RTC DS3231","CHECKING...",CD_TEXT3);animBootBarV2(22,CD_CYAN_DIM);
  if(rtc.begin()){rtcAvailable=true;char tb[8];dtostrf(rtc.getTemperature(),4,1,tb);drawBootRow(130,1,"RTC DS3231","OK "+String(tb)+"C",CD_SUCCESS);}
  else drawBootRow(130,1,"RTC DS3231","NOT FOUND",CD_LATE);
  animBootBarV2(30,CD_CYAN);delay(60);

  // NFC
  drawBootRow(147,2,"NFC PN532","CHECKING...",CD_TEXT3);animBootBarV2(38,CD_CYAN_DIM);
  nfc.begin();if(nfc.getFirmwareVersion()){nfcAvailable=true;nfc.SAMConfig();drawBootRow(147,2,"NFC PN532","READY",CD_SUCCESS);}
  else drawBootRow(147,2,"NFC PN532","NOT FOUND",CD_LATE);
  animBootBarV2(46,CD_CYAN);delay(60);

  // FP
  drawBootRow(164,3,"FINGERPRINT AS608","CHECKING...",CD_TEXT3);animBootBarV2(52,CD_CYAN_DIM);
  if(finger.verifyPassword()){fpAvailable=true;drawBootRow(164,3,"FINGERPRINT AS608","READY",CD_SUCCESS);}
  else drawBootRow(164,3,"FINGERPRINT AS608","NOT FOUND",CD_LATE);
  animBootBarV2(58,CD_CYAN);delay(60);

  // Buzzer
  drawBootRow(181,7,"AUDIO BUZZER","PWM READY",CD_SUCCESS);animBootBarV2(66,CD_CYAN);buzzTone(880,60);delay(60);

  // ESP-NOW
  drawBootRow(198,4,"ESP-NOW","INITIALIZING...",CD_TEXT3);animBootBarV2(75,CD_CYAN_DIM);
  WiFi.mode(WIFI_STA);WiFi.disconnect();
  esp_wifi_set_channel(CFG_ESPNOW_CHANNEL,WIFI_SECOND_CHAN_NONE);
  if(esp_now_init()!=ESP_OK){
    drawBootRow(198,4,"ESP-NOW","INIT FAILED",CD_ERROR);
  } else {
    esp_now_register_send_cb(onEspNowSend);esp_now_register_recv_cb(onEspNowRecv);
    esp_now_peer_info_t peer;memset(&peer,0,sizeof(peer));
    memcpy(peer.peer_addr,s3Mac,6);peer.channel=CFG_ESPNOW_CHANNEL;peer.encrypt=false;
    esp_now_add_peer(&peer);
    animBootBarV2(85,CD_CYAN);delay(60);
    sendHeartbeat();
    drawBootRow(198,4,"ESP-NOW",s3Connected?"S3 ONLINE":"S3 OFFLINE",s3Connected?CD_SUCCESS:CD_LATE);
  }

  animBootBarV2(100,CD_SUCCESS);delay(80);
  uint16_t fc=s3Connected?CD_SUCCESS:(rtcAvailable?CD_LATE:CD_ERROR);
  for(int fl=0;fl<3;fl++){uint16_t c=(fl%2==0)?fc:CD_CYAN;tft.fillRect(0,0,3,240,c);tft.fillRect(317,0,3,240,c);delay(100);}
  tft.fillRect(0,0,3,240,CD_CYAN);tft.fillRect(317,0,3,240,CD_CYAN_DIM);
  tft.fillRect(60,218,200,16,TFT_BLACK);tft.setTextColor(fc);
  tft.drawCentreString(s3Connected?">> SYSTEM ONLINE <<":(rtcAvailable?">> OFFLINE MODE (RTC) <<":">> CHECK HARDWARE <<"),160,220,1);
  if(s3Connected)soundBootOK();else if(rtcAvailable)soundBootWarn();else soundBootError();
  delay(1200);

  DBG2("BOOT","RTC",rtcAvailable?"OK":"FAIL");DBG2("BOOT","NFC",nfcAvailable?"OK":"FAIL");
  DBG2("BOOT","FP",fpAvailable?"OK":"FAIL");DBG2("BOOT","SD",sdAvailable?"OK":"FAIL");
  DBG2("BOOT","S3",s3Connected?"ONLINE":"OFFLINE");
  Serial.println("======== BOOT COMPLETE ========");

  // Stagger all timers so they dont fire simultaneously
  lastHeartbeatSent = millis();
  lastHealthCheck   = millis() + 30000; // first health check after 30s

  bootComplete=true;
  delay(500);  // Let SPI bus settle after boot animation
  drawMainLayout();
}

// ── LOOP — no delay() here, same as SAS v7.0 ─────────────────
void loop(){
  if(isProcessing)return;
  unsigned long now=millis();

  // ENROLL MODE
  if(enrollMode){
    if(now-enrollModeStart>CFG_ENROLL_TIMEOUT_MS){enrollMode=false;drawMainLayout();return;}
    static unsigned long lastHdr=0;if(now-lastHdr>1000){lastHdr=now;drawEnrollHeader();}
    if(pendingEnrollCmd){pendingEnrollCmd=false;PktEnrollStart cmd=pendingEnroll;runEnrollmentByCommand(cmd);enrollMode=false;}
    return;
  }

  // PENDING ENROLL CMD
  if(pendingEnrollCmd&&!enrollMode){
    pendingEnrollCmd=false;enrollMode=true;enrollModeStart=millis();
    PktEnrollStart cmd=pendingEnroll;runEnrollmentByCommand(cmd);return;
  }

  // CLOCK — every 1s
  static unsigned long lastClock=0;
  if(now-lastClock>1000){lastClock=now;updateClock();}

  // HEARTBEAT
  if(now-lastHeartbeatSent>CFG_HEARTBEAT_MS) sendHeartbeat();

  // HEALTH CHECK — every 60s
  if(now-lastHealthCheck>HEALTH_INTERVAL_MS){lastHealthCheck=now;runHealthCheck();}

  // BACKLIGHT
  {unsigned long idle=now-lastScanTime;ledcWrite(TFT_BL,idle>120000?20:idle>45000?80:255);}

  // OFFLINE SYNC
  if(s3Connected&&sdAvailable&&pendingTapCount>0&&!syncInProgress)sdSyncOfflineTaps();

  // NFC SCAN
  if(nfcAvailable){
    static unsigned long lastNfc=0;
    if(now-lastNfc>=3000){
      String uid=readNFC();
      if(uid.length()>0){
        uint32_t key=nfcHash(uid);
        if(!isCoolingDown(key)){lastNfc=now;setCooldown(key);processAttendance(uid,"",METHOD_NFC);}
        return;
      }
    }
  }

  // FINGERPRINT SCAN
  if(fpAvailable){
    static unsigned long lastFp=0;
    if(now-lastFp>=3000){
      if(finger.getImage()==FINGERPRINT_OK){
        isProcessing=true;lastFp=now;lastScanTime=now;
        drawVerifying(METHOD_FINGERPRINT);animateVerifying(METHOD_FINGERPRINT);
        int fpId=doFingerprintSearch();
        if(fpId==-4){buzzTone(600,200);showResult("FINGERPRINT","DENIED","LOW CONFIDENCE — TRY AGAIN","",METHOD_FINGERPRINT);}
        else if(fpId<0){buzzTone(600,300);showResult(fpId==-1?"FINGERPRINT":"SENSOR","DENIED",fpId==-1?"NOT REGISTERED":"READ ERROR","",METHOD_FINGERPRINT);}
        else{
          uint32_t key=(uint32_t)fpId;
          if(!isCoolingDown(key)){
            setCooldown(key);
            String uid=fpGetUserId(fpId);
            if(uid.length()==0)showResult("FINGERPRINT","DENIED","SLOT NOT IN MAP — RE-ENROLL","",METHOD_FINGERPRINT);
            else processAttendance("FP:"+String(fpId),uid,METHOD_FINGERPRINT);
          }
        }
        _forceSysRedraw=true;_rightPanelDrawn=false;isProcessing=false;drawMainLayout();
      }
    }
  }
  // NO delay() — Arduino framework yields between loop() calls naturally
}
