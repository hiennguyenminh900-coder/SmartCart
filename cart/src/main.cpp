#include <Arduino.h>
#include <SPI.h>
#include <MFRC522.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <BLEDevice.h>
#include <BLEAdvertising.h>
#include <math.h>
#include "qr_code_lib.h"
#include "config.h"

// DOIT ESP32 DevKit V1 test-board pin assignment.
constexpr int RFID_CS = 21, RFID_RST = 22;
constexpr int TFT_CS = 17, TFT_DC = 26, TFT_RST = 25;
MFRC522 rfid(RFID_CS, RFID_RST);
Adafruit_ILI9341 tft(TFT_CS, TFT_DC, TFT_RST);
constexpr int BUZZER = 14, BUTTON = PAYMENT_BUTTON_PIN;
struct Product { const char *uid, *name; long price; };
Product products[] = {
 {"04 73 22 06 3B 02 89", "Coca Cola", 10000},
 {"04 23 BD 09 3B 02 89", "Banh Mi", 15000},
 {"04 C3 9F E6 39 02 89", "Sua Tuoi", 8000},
 {"04 33 85 07 3B 02 89", "Snack", 12000},
 {"04 03 CD 08 3B 02 89", "POVIDONE_IODINE", 5000}
};
enum Phase : uint8_t { SHOPPING, VERIFYING, PAYMENT, UNLOAD };
Phase phase = SHOPPING;
Preferences prefs;
uint8_t mask = 0;
uint32_t sequence = 1;
String orderId;
bool orderAccepted = false, weightAlarm = true, zeroSet = false, stable = false;
bool storageHealthy = true;
uint32_t lastStorageTry = 0;
long zeroRaw = 0, latestRaw = 0;
float weight = NAN, samples[8];
uint8_t sampleCount = 0, sampleAt = 0;
uint32_t sampledAt = 0, lastRawAt = 0, lastNet = 0, lastPoll = 0, lastWifi = 0;
uint32_t verifyStart = 0, lastScan = 0, goodSince = 0;
int actionProduct = -1;
float actionBefore = 0;
uint8_t targetMask = 0;
bool buttonWasDown = false;
bool buttonRawDown = false;
uint32_t buttonChangedAt = 0;
bool readerNeedsRestart = false;
String serialLine;
portMUX_TYPE hxMux = portMUX_INITIALIZER_UNLOCKED;

long total() { long n=0; for(int i=0;i<5;i++) if(mask&(1<<i)) n+=products[i].price; return n; }
int countItems() { int n=0; for(int i=0;i<5;i++) if(mask&(1<<i)) n++; return n; }
float expected(uint8_t m) { float g=0; for(int i=0;i<5;i++) if(m&(1<<i)) g+=PRODUCT_WEIGHTS_G[i]; return g; }
bool configured() { if(COUNTS_PER_GRAM==0) return false; for(float g:PRODUCT_WEIGHTS_G) if(g<=0) return false; return true; }
bool fresh() { return configured() && zeroSet && stable && millis()-sampledAt<1500; }
bool matches(uint8_t m) { return !ENABLE_WEIGHT_CHECK || (fresh() && fabsf(weight-expected(m))<=fmaxf(MIN_TOLERANCE_G,expected(m)*REL_TOLERANCE)); }
void beep(int ms) { digitalWrite(BUZZER,HIGH); delay(ms); digitalWrite(BUZZER,LOW); }
void message(const String& a,const String& b="",uint16_t color=ILI9341_YELLOW) {
 tft.fillScreen(ILI9341_BLACK); tft.setTextSize(2); tft.setTextColor(color);
 tft.setCursor(6,80); tft.println(a); tft.setCursor(6,120); tft.println(b);
}
void saveSession() {
 // One blob avoids mixing mask/order/phase if power fails between individual writes.
 struct Record { uint32_t version,seq; uint8_t items,state,accepted,reserved; char id[32]; } r{};
 r.version=1; r.seq=sequence; r.items=mask; r.state=phase==VERIFYING?SHOPPING:phase;
 r.accepted=orderAccepted; orderId.toCharArray(r.id,sizeof(r.id));
 storageHealthy=prefs.putBytes("session",&r,sizeof(r))==sizeof(r);
 if(!storageHealthy) { weightAlarm=true; message("LOI LUU NVS","Khong tat nguon"); }
}
void loadSession() {
 struct Record { uint32_t version,seq; uint8_t items,state,accepted,reserved; char id[32]; } r{};
 if(prefs.getBytesLength("session")==sizeof(r) && prefs.getBytes("session",&r,sizeof(r))==sizeof(r) && r.version==1 && r.state<=UNLOAD) {
   sequence=r.seq; mask=r.items&31; phase=(Phase)r.state; r.id[31]=0;
   orderId=r.id; orderAccepted=r.accepted;
 }
 zeroSet=prefs.getBool("zeroSet",false); zeroRaw=prefs.getLong("zero",0);
}
void drawCart() {
 tft.fillScreen(ILI9341_BLACK); tft.setTextSize(2); tft.setTextColor(ILI9341_CYAN);
 tft.setCursor(8,8); tft.println("--- GIO HANG ---");
 int y=38; for(int i=0;i<5;i++) if(mask&(1<<i)) {
   tft.setCursor(8,y); tft.setTextColor(ILI9341_WHITE); tft.print(products[i].name);
   tft.setCursor(205,y); tft.setTextColor(ILI9341_GREEN); tft.print(products[i].price); y+=25;
 }
 tft.setCursor(8,180); tft.setTextColor(ILI9341_YELLOW); tft.printf("TONG: %ld VND",total());
 tft.setCursor(8,210); tft.setTextSize(1); tft.setTextColor(weightAlarm?ILI9341_RED:ILI9341_GREEN);
 tft.print(!ENABLE_WEIGHT_CHECK?"DEMO: DA TAT KIEM TRA CAN":weightAlarm?"KIEM TRA CAN / KHOI LUONG":"CAN OK - NHAN NUT THANH TOAN");
}
// Read one HX711 conversion without waiting for DOUT. All access occurs in loop().
void tickScale() {
 if(!ENABLE_WEIGHT_CHECK) { stable=false; return; }
 if(digitalRead(HX_DOUT)!=LOW) { if(millis()-lastRawAt>1500) stable=false; return; }
 uint32_t bits=0;
 portENTER_CRITICAL(&hxMux);
 for(int i=0;i<24;i++) {
   digitalWrite(HX_SCK,HIGH); delayMicroseconds(1);
   bits=(bits<<1)|digitalRead(HX_DOUT);
   digitalWrite(HX_SCK,LOW); delayMicroseconds(1);
 }
 digitalWrite(HX_SCK,HIGH); delayMicroseconds(1); digitalWrite(HX_SCK,LOW);
 portEXIT_CRITICAL(&hxMux);
 latestRaw=(bits&0x800000)?(long)(bits|0xFF000000):(long)bits;
 if(millis()-lastRawAt>350) { sampleCount=0; stable=false; }
 lastRawAt=millis();
 if(!zeroSet || COUNTS_PER_GRAM==0) { stable=false; return; }
 samples[sampleAt++%8]=(latestRaw-zeroRaw)/COUNTS_PER_GRAM;
 if(sampleCount<8) sampleCount++;
 if(sampleCount<8) return;
 float lo=samples[0],hi=lo,sum=0;
 for(float x:samples) { lo=fminf(lo,x); hi=fmaxf(hi,x); sum+=x; }
 weight=sum/8; stable=hi-lo<=12; if(stable) sampledAt=millis();
}
String tlv(const String& tag,const String& value) { return tag+(value.length()<10?"0":"")+String(value.length())+value; }
String vietQR(long amount) {
 String consumer=tlv("00","A000000727")+tlv("01",tlv("00",BANK_BIN)+tlv("01",BANK_ACCOUNT))+tlv("02","QRIBFTTA");
 String p=tlv("00","01")+tlv("01","12")+tlv("38",consumer)+tlv("53","704")+tlv("54",String(amount))+tlv("58","VN")+tlv("62",tlv("08","ThanhToanGioHang "+orderId))+"6304";
 uint16_t crc=0xFFFF; for(unsigned i=0;i<p.length();i++) { crc^=(uint16_t)(uint8_t)p[i]<<8; for(int j=0;j<8;j++) crc=crc&0x8000?(crc<<1)^0x1021:crc<<1; }
 char hex[5]; snprintf(hex,sizeof(hex),"%04X",crc); return p+hex;
}
void drawQR() {
 QRCode q; uint8_t data[qrcode_getBufferSize(7)]; String p=vietQR(total());
 if(qrcode_initText(&q,data,7,ECC_LOW,p.c_str())<0) { message("LOI TAO QR",orderId); return; }
 tft.fillScreen(ILI9341_WHITE); tft.setTextColor(ILI9341_BLACK); tft.setTextSize(2);
 tft.setCursor(6,5); tft.printf("Tong: %ld VND",total());
 tft.setTextSize(1); tft.setCursor(6,28); tft.print(orderId);
 // Version 7: 45 modules. Add four white modules on every side, fit 240px height.
 int s=3,x0=(320-q.size*s)/2,y0=57;
 for(int y=0;y<q.size;y++) for(int x=0;x<q.size;x++) if(qrcode_getModule(&q,x,y)) tft.fillRect(x0+x*s,y0+y*s,s,s,ILI9341_BLACK);
 tft.setCursor(6,221); tft.setTextColor(ILI9341_RED); tft.print(!ENABLE_WEIGHT_CHECK?"CHO THANH TOAN - CAN DANG TAT":weightAlarm?"CAN BAT THUONG - KIEM TRA HANG":"DANG CHO THANH TOAN");
}
int request(const String& url,const String* body,String& response) {
 if(WiFi.status()!=WL_CONNECTED) return -1;
 HTTPClient h; h.setConnectTimeout(600); h.setTimeout(800); h.begin(String(BACKEND_URL)+url);
 h.addHeader("X-Cart-Key",CART_API_KEY); int code;
 if(body) { h.addHeader("Content-Type","application/json"); code=h.POST(*body); } else code=h.GET();
 response=code>0?h.getString():""; h.end(); return code;
}
void tickNetwork() {
 uint32_t now=millis();
 if(WiFi.status()!=WL_CONNECTED) { if(now-lastWifi>7000) { lastWifi=now; WiFi.reconnect(); } return; }
 String response;
 if(phase==PAYMENT && now-lastPoll>=2000 && now-lastNet<3000) {
   lastPoll=now;
   // Query existing order BEFORE retrying POST; never reset a paid order.
   int code=request("/api/status?ma_don_hang="+orderId,nullptr,response);
   String compact=response; compact.replace(" ",""); compact.replace("\n",""); compact.replace("\r","");
   if(code==200 && compact.indexOf("\"paid\":true")>=0) {
     phase=UNLOAD; mask=0; orderAccepted=true; sequence++; goodSince=0; saveSession();
     message("DA THANH TOAN",ENABLE_WEIGHT_CHECK?"Lay het hang ra":"DEMO: can dang tat",ILI9341_GREEN); beep(200); return;
   }
   if(code==200) { if(!orderAccepted) { orderAccepted=true; saveSession(); drawQR(); } }
   else if(code==404) {
     String names; for(int i=0;i<5;i++) if(mask&(1<<i)) { if(names.length()) names+=", "; names+=products[i].name; }
     String body="{\"cart_id\":\""+String(CART_ID)+"\",\"ma_don_hang\":\""+orderId+"\",\"tong_tien\":"+String(total())+",\"danh_sach_mon\":\""+names+"\"}";
     int posted=request("/api/order",&body,response);
     if(posted>=200 && posted<300) { orderAccepted=true; saveSession(); drawQR(); }
     else Serial.printf("Order HTTP %d\n",posted);
   }
   return; // At most one network branch per loop; scale is sampled again next loop.
 }
 if(now-lastNet>=3000) {
   lastNet=now;
   String body="{\"cart_id\":\""+String(CART_ID)+"\",\"item_count\":"+countItems()+",\"weight_check_enabled\":"+(ENABLE_WEIGHT_CHECK?"true":"false")+",\"weight_alarm\":"+(weightAlarm?"true":"false")+",\"weight_ready\":"+(fresh()?"true":"false")+",\"checkout\":"+(phase==PAYMENT?"true":"false")+",\"phase\":"+String((int)phase)+",\"weight_g\":"+(fresh()?String(weight,1):"null")+"}";
   request("/api/cart/state",&body,response);
 }
}
void tickSerial() {
 while(Serial.available()) { char c=Serial.read(); if(c=='\n') {
   serialLine.trim();
   if(serialLine=="RAW") Serial.printf("raw=%ld zero=%ld grams=%.2f stable=%d\n",latestRaw,zeroRaw,weight,stable);
   if(serialLine=="RFID") {
     if(phase==SHOPPING && storageHealthy) readerNeedsRestart=true;
     else Serial.println("[RFID] Manual restart refused: checkout/unload/storage recovery active");
   }
   if(serialLine=="TARE") {
     if(mask || phase!=SHOPPING || millis()-lastRawAt>1000) Serial.println("TARE refused: session active or HX711 offline");
     else { zeroRaw=latestRaw; zeroSet=true; prefs.putLong("zero",zeroRaw); prefs.putBool("zeroSet",true); sampleCount=0; stable=false; Serial.println("Empty basket zero saved. Use RAW with a known mass to calculate counts/gram."); }
   }
   serialLine="";
 } else if(serialLine.length()<64) serialLine+=c; }
}
void restartReaderForNewSession() {
 // QR drawing and RFID share VSPI. Deselect TFT before restoring the reader.
 // The original working firmware also reinitialized MFRC522 after checkout.
 digitalWrite(TFT_CS,HIGH);
 digitalWrite(RFID_CS,HIGH);
 rfid.PCD_Init();
 lastScan=millis();
 byte version=rfid.PCD_ReadRegister(MFRC522::VersionReg);
 Serial.printf("[RFID] New session: reader reinitialized, version=0x%02X\n",version);
 if(version==0x00 || version==0xFF) Serial.println("[RFID] No valid SPI response: check RFID power, CS and MISO wiring");
}
void tickRFID() {
 if(phase!=SHOPPING || millis()-lastScan<900) return;
 if(!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) return;
 String uid; for(byte i=0;i<rfid.uid.size;i++) { if(i) uid+=" "; if(rfid.uid.uidByte[i]<16) uid+="0"; uid+=String(rfid.uid.uidByte[i],HEX); } uid.toUpperCase();
 rfid.PICC_HaltA(); rfid.PCD_StopCrypto1(); lastScan=millis();
 Serial.printf("[RFID] UID=%s\n",uid.c_str());
 int found=-1; for(int i=0;i<5;i++) if(uid==products[i].uid) found=i;
 if(found<0) { beep(150); return; }
 // Validate entire current basket first: an unscanned item cannot be absorbed into a new baseline.
 if(weightAlarm || !matches(mask)) { message("KIEM TRA CAN","Khoi phuc dung hang",ILI9341_RED); beep(150); return; }
 if(!ENABLE_WEIGHT_CHECK) {
   mask^=(1<<found); saveSession(); drawCart(); beep(60); return;
 }
 actionProduct=found; actionBefore=weight; targetMask=mask^(1<<found); phase=VERIFYING; verifyStart=millis(); goodSince=0;
 message((mask&(1<<found))?"HAY LAY SAN PHAM":"HAY DAT SAN PHAM",products[found].name);
}
void setup() {
 Serial.begin(115200); pinMode(BUZZER,OUTPUT); pinMode(BUTTON,INPUT_PULLUP);
 digitalWrite(BUZZER,LOW);
 buttonRawDown=buttonWasDown=(digitalRead(BUTTON)==LOW);
 buttonChangedAt=millis();
 pinMode(HX_DOUT,INPUT); pinMode(HX_SCK,OUTPUT); digitalWrite(HX_SCK,LOW);
 prefs.begin("smartcart-v2",false); loadSession();
 SPI.begin(18,19,23); pinMode(RFID_CS,OUTPUT); digitalWrite(RFID_CS,HIGH); pinMode(TFT_CS,OUTPUT); digitalWrite(TFT_CS,HIGH);
 tft.begin(); tft.setRotation(1); rfid.PCD_Init();
 WiFi.mode(WIFI_STA); WiFi.begin(WIFI_SSID,WIFI_PASSWORD);
 String name=String("SC-")+CART_ID; BLEDevice::init(name.c_str());
 BLEAdvertisementData adv; adv.setName(name.c_str());
 auto a=BLEDevice::getAdvertising(); a->setAdvertisementData(adv); a->setMinInterval(160); a->setMaxInterval(320); a->start();
 if(phase==UNLOAD) message("DA THANH TOAN",ENABLE_WEIGHT_CHECK?"Lay het hang ra":"DEMO: can dang tat");
 else if(phase==PAYMENT) message("KHOI PHUC DON",orderId);
 else drawCart();
 Serial.println("Commands: RAW, TARE (empty basket only), RFID (restart reader in shopping mode).");
 Serial.printf("Payment button: GPIO%d to GND, debounce %lu ms; buzzer: GPIO%d\n",BUTTON,(unsigned long)BUTTON_DEBOUNCE_MS,BUZZER);
 Serial.println(ENABLE_WEIGHT_CHECK?"Weight check ENABLED":"DEMO: weight check DISABLED; HX711 not required");
}
void loop() {
 tickScale(); tickSerial(); uint32_t now=millis();
 if(!storageHealthy) {
   if(now-lastStorageTry>1000) { lastStorageTry=now; saveSession(); }
   delay(5); return;
 }
 if(phase==VERIFYING) {
   float delta=(mask&(1<<actionProduct))?-PRODUCT_WEIGHTS_G[actionProduct]:PRODUCT_WEIGHTS_G[actionProduct];
   bool actionMatches=matches(targetMask) && fabsf((weight-actionBefore)-delta)<=fmaxf(MIN_TOLERANCE_G,PRODUCT_WEIGHTS_G[actionProduct]*REL_TOLERANCE);
   if(actionMatches) { if(!goodSince) goodSince=now; if(now-goodSince>=900) {
     mask=targetMask; phase=SHOPPING; weightAlarm=false; saveSession(); drawCart(); beep(60);
   }} else goodSince=0;
   if(phase==VERIFYING && now-verifyStart>12000) { phase=SHOPPING; weightAlarm=!matches(mask); message("SAI KHOI LUONG","Khoi phuc hang, thu lai",ILI9341_RED); beep(150); }
 } else if(phase==UNLOAD) {
   weightAlarm=!matches(0);
   if(!weightAlarm) { if(!goodSince) goodSince=now; if(now-goodSince>1500) {
     phase=SHOPPING; orderId=""; orderAccepted=false; goodSince=0;
     readerNeedsRestart=true; saveSession(); drawCart();
   }} else goodSince=0;
 } else {
   bool previous=weightAlarm; weightAlarm=!matches(mask);
   if(previous!=weightAlarm) { if(phase==SHOPPING) drawCart(); else if(orderAccepted) drawQR(); }
 }
 bool rawDown=digitalRead(BUTTON)==LOW;
 uint32_t buttonNow=millis();
 if(rawDown!=buttonRawDown) { buttonRawDown=rawDown; buttonChangedAt=buttonNow; }
 bool pressed=false;
 if(buttonNow-buttonChangedAt>=BUTTON_DEBOUNCE_MS && buttonWasDown!=buttonRawDown) {
   buttonWasDown=buttonRawDown; pressed=buttonWasDown;
 }
 if(pressed && phase==SHOPPING && total()>0 && !weightAlarm && matches(mask)) {
   // Fixed, cart-scoped identifier persists across retries/reboots. No cancellation deletes an order.
   char id[32]; snprintf(id,sizeof(id),"DON%s%010lu",CART_ID,(unsigned long)sequence);
   orderId=id; phase=PAYMENT; orderAccepted=false; saveSession(); lastPoll=millis()-2000;
   message("DANG GUI DON",orderId);
 }
 if(storageHealthy) {
   if(readerNeedsRestart) { restartReaderForNewSession(); readerNeedsRestart=false; }
   tickRFID(); if(storageHealthy) tickNetwork();
 }
 delay(2);
}

