#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include "config.h"
struct Observation { int rssi; };
QueueHandle_t observations;
BLEScan* scanner;
class Callbacks:public BLEAdvertisedDeviceCallbacks {
 void onResult(BLEAdvertisedDevice d) override {
   if(!d.haveName() || String(d.getName().c_str())!=String("SC-")+CART_ID) return;
   Observation o{d.getRSSI()}; xQueueOverwrite(observations,&o);
 }
};
void scanTask(void*) { while(true) { scanner->start(1,false); scanner->clearResults(); vTaskDelay(pdMS_TO_TICKS(20)); } }
bool post(const char* path,const String& body) {
 HTTPClient h; h.setConnectTimeout(600); h.setTimeout(800); h.begin(String(BACKEND_URL)+path);
 h.addHeader("Content-Type","application/json"); h.addHeader("X-API-Key",STATION_API_KEY);
 int status=h.POST(body); h.end(); if(status<200||status>=300) Serial.printf("Station HTTP %d\n",status);
 return status>=200&&status<300;
}
void setup() {
 Serial.begin(115200); WiFi.mode(WIFI_STA); WiFi.begin(WIFI_SSID,WIFI_PASSWORD);
 observations=xQueueCreate(1,sizeof(Observation)); BLEDevice::init("SmartCart-Station");
 scanner=BLEDevice::getScan(); scanner->setAdvertisedDeviceCallbacks(new Callbacks(),true);
 scanner->setActiveScan(true); scanner->setInterval(100); scanner->setWindow(80);
 xTaskCreate(scanTask,"ble-scan",4096,nullptr,1,nullptr);
}
void loop() {
 static uint32_t heartbeat=0,retry=0; uint32_t now=millis();
 if(WiFi.status()!=WL_CONNECTED) {
   if(now-retry>7000) { retry=now; WiFi.reconnect(); }
   // Drop offline observations: replaying stale RSSI must not extend presence.
   xQueueReset(observations); delay(50); return;
 }
 Observation o;
 if(xQueueReceive(observations,&o,0)==pdTRUE) {
   post("/api/ble/seen",String("{\"station_id\":\"")+STATION_ID+"\",\"cart_id\":\""+CART_ID+"\",\"rssi\":"+o.rssi+"}");
 }
 if(now-heartbeat>=4000) { heartbeat=now; post("/api/ble/station/heartbeat",String("{\"station_id\":\"")+STATION_ID+"\"}"); }
 delay(250);
}
