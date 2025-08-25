#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <BLEClient.h>
#include <WiFi.h>
#include <HTTPClient.h>

#define DEVICE_NAME "BC54"
#define BLE_UUID_BP_SERVICE    "00001810-0000-1000-8000-00805f9b34fb"
#define BLE_UUID_BP_MEASURE    "00002A35-0000-1000-8000-00805f9b34fb"
#define BLE_UUID_CCCD          BLEUUID((uint16_t)0x2902)

// WiFi & ThingSpeak Configuration
const char* ssid = "YOUR_WIFI_SSID";           // Your WiFi SSID
const char* password = "YOUR_WIFI_PASSWORD";   // Your WiFi password
const char* apiKey = "YOUR_API_KEY";           // Your ThingSpeak API Key
const char* channelID = "YOUR_CHANNEL_ID";     // Your ThingSpeak Channel ID
const char* server = "http://api.thingspeak.com";

// BLE Variables
BLEClient* pClient = nullptr;
bool deviceConnected = false;
bool bondingComplete = false;
BLEAdvertisedDevice* targetDevice = nullptr;
BLERemoteCharacteristic* pBPMeasurementChar = nullptr;
uint32_t passkey = 0;
bool passkeyReceived = false;   
static boolean doConnect = false;
static boolean connected = false;

// ThingSpeak rate limiting
unsigned long lastThingSpeakUpdate = 0;
const unsigned long thingSpeakDelay = 15000; // 15 seconds between updates

// Function to send data to ThingSpeak
void sendToThingSpeak(int systolic, int diastolic, int meanAP, int heartRate) {
  // Check if WiFi is connected
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[ThingSpeak] WiFi not connected, skipping upload");
    return;
  }

  // Rate limiting - ThingSpeak has a 15-second minimum between updates
  unsigned long currentTime = millis();
  if (currentTime - lastThingSpeakUpdate < thingSpeakDelay) {
    Serial.println("[ThingSpeak] Rate limited, skipping upload");
    return;
  }

  HTTPClient http;
  String url = String(server) + "/update?api_key=" + String(apiKey);
  
  // Add field data (adjust field numbers as needed for your channel)
  url += "&field1=" + String(systolic);      // Systolic pressure
  url += "&field2=" + String(diastolic);     // Diastolic pressure  
  url += "&field3=" + String(meanAP);        // Mean arterial pressure
  url += "&field4=" + String(heartRate);     // Heart rate

  Serial.println("[ThingSpeak] Sending data: " + url);
  
  http.begin(url);
  int httpResponseCode = http.GET();
  
  if (httpResponseCode > 0) {
    String response = http.getString();
    Serial.println("[ThingSpeak] Response code: " + String(httpResponseCode));
    Serial.println("[ThingSpeak] Response: " + response);
    
    if (httpResponseCode == 200) {
      Serial.println("[ThingSpeak] Data sent successfully!");
      lastThingSpeakUpdate = currentTime;
    } else {
      Serial.println("[ThingSpeak] Error sending data");
    }
  } else {
    Serial.println("[ThingSpeak] Error in HTTP request: " + String(httpResponseCode));
  }
  
  http.end();
}

// Function to handle BLE BP Measurement notifications
void handleBPNotify(BLERemoteCharacteristic* pChar, uint8_t* pData, size_t length, bool isNotify) {
  if (length < 7) return;

  uint8_t flags = pData[0];
  int offset = 1;

  // Parse Systolic (little-endian)
  uint16_t systolic = (pData[offset + 1] << 8) | pData[offset];
  offset += 2;

  // Parse Diastolic (little-endian)
  uint16_t diastolic = (pData[offset + 1] << 8) | pData[offset];
  offset += 2;

  // Parse Mean Arterial Pressure (MAP) (little-endian)
  uint16_t meanAP = (pData[offset + 1] << 8) | pData[offset];
  offset += 2;

  // Skip timestamp if present (bit 1)
  if (flags & 0x02) {
    offset += 7; // 7-byte timestamp
  }

  // Parse Heart Rate if present (bit 2)
  uint16_t heartRate = 0;
  if (flags & 0x04 && length >= offset + 2) {
    heartRate = (pData[offset + 1] << 8) | pData[offset];
    offset += 2;
  }

  // Skip User ID (1 byte) and Measurement Status (2 bytes) if present
  if (flags & 0x08) offset += 1;  // User ID
  if (flags & 0x10) offset += 2;  // Measurement Status

  // Print measurements with units
  Serial.printf("Measurement: Systolic=%d mmHg, Diastolic=%d mmHg, MAP=%d mmHg, HR=%d BPM\n", 
                systolic, diastolic, meanAP, heartRate);

  // Send data to ThingSpeak
  sendToThingSpeak(systolic, diastolic, meanAP, heartRate);
}

// BLE Callbacks
class MyAdvertisedDeviceCallbacks : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice advertisedDevice) {
    if (advertisedDevice.getName() == DEVICE_NAME) {
      BLEDevice::getScan()->stop();
      targetDevice = new BLEAdvertisedDevice(advertisedDevice);
      Serial.println("[BLE] BC54 found! Stopping scan.");  
      doConnect = true;
    }
  }
};

class MyClientCallback : public BLEClientCallbacks {
  void onConnect(BLEClient* pClient) {
    deviceConnected = true;
    connected = true;
    Serial.println("[BLE] Connected to BC54");
  }
  void onDisconnect(BLEClient* pClient) {
    deviceConnected = false;
    connected = false;
    bondingComplete = false;
    Serial.println("[BLE] Disconnected. Restarting scan.");
    BLEDevice::getScan()->start(0);  
    doConnect = true; 
  }
};

class MySecurityCallback : public BLESecurityCallbacks {
  uint32_t onPassKeyRequest() {
    Serial.print("[BLE] Enter Passkey: ");
    while (Serial.available() == 0);  // Wait for user input
    passkey = Serial.parseInt();
    Serial.printf("[BLE] Using passkey: %06d\n", passkey);
    return passkey;
  }
  void onPassKeyNotify(uint32_t passkey) {
    Serial.printf("[BLE] BC54 PassKey: %06d\n", passkey);
    Serial.println("Enter this passkey on BC54 within 15 seconds");
    ::passkey = passkey;
    passkeyReceived = true;
  }
  bool onConfirmPIN(uint32_t passkey) {
    Serial.printf("[BLE] Confirming passkey: %06d\n", passkey);
    return true;
  }
  bool onSecurityRequest() {
    Serial.println("[BLE] Security request received");
    return true;
  }
  void onAuthenticationComplete(esp_ble_auth_cmpl_t auth_cmpl) {
    bondingComplete = auth_cmpl.success;
    Serial.println(auth_cmpl.success ? "[BLE] Bonding successful" : "[BLE] Bonding failed");
  }
};

void setup() {
  Serial.begin(9600);
  Serial.println("[BLE] Initializing BLE BP Monitor...");

  // Initialize WiFi
  WiFi.begin(ssid, password);
  Serial.println("[WiFi] Connecting...");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\n[WiFi] Connected!");
  Serial.print("[WiFi] IP address: ");
  Serial.println(WiFi.localIP());

  // Initialize BLE
  BLEDevice::init("ESP32_BP_Monitor");
  BLEDevice::setEncryptionLevel(ESP_BLE_SEC_ENCRYPT);
  BLEDevice::setSecurityCallbacks(new MySecurityCallback());

  esp_ble_auth_req_t auth_req = ESP_LE_AUTH_REQ_SC_MITM_BOND;
  esp_ble_io_cap_t iocap = ESP_IO_CAP_KBDISP;
  esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth_req, sizeof(uint8_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &iocap, sizeof(uint8_t));

  BLEScan* pScan = BLEDevice::getScan();
  pScan->setAdvertisedDeviceCallbacks(new MyAdvertisedDeviceCallbacks());
  pScan->setActiveScan(true);
  pScan->start(0);

  Serial.println("[BLE] Scanning for BC54...");
}

void connectToDevice() {
  if (pClient) {
    pClient->disconnect();
    delete pClient;
    pClient = nullptr;
  }

  pClient = BLEDevice::createClient();
  pClient->setClientCallbacks(new MyClientCallback());

  if (pClient->connect(targetDevice)) {
    Serial.println("[BLE] Connected, initiating secure bonding...");
    esp_bd_addr_t remoteAddr;
    memcpy(remoteAddr, targetDevice->getAddress().getNative(), 6);
    esp_ble_set_encryption(remoteAddr, ESP_BLE_SEC_ENCRYPT_MITM);

    unsigned long bondStart = millis();
    while (!bondingComplete && (millis() - bondStart < 20000)) {
      if (passkeyReceived) {
        Serial.println("[BLE] Passkey received - completing bonding");
        break;
      }
      delay(10);
    }

    if (bondingComplete) {
      Serial.println("[BLE] Configuring BP service...");
      BLERemoteService* pService = pClient->getService(BLE_UUID_BP_SERVICE);
      if (pService) {
        Serial.println("[BLE] Blood Pressure service found!");
        pBPMeasurementChar = pService->getCharacteristic(BLE_UUID_BP_MEASURE);
        if (pBPMeasurementChar) {
          Serial.println("[BLE] Blood Pressure characteristic found!");
          if (pBPMeasurementChar->canIndicate() || pBPMeasurementChar->canNotify()) {
            pBPMeasurementChar->registerForNotify(handleBPNotify);
            uint8_t enableNotify[] = {0x02, 0x00};
            pBPMeasurementChar->getDescriptor(BLE_UUID_CCCD)->writeValue(enableNotify, 2, true);
            Serial.println("[BLE] Notifications enabled.");
          } else {
            Serial.println("[BLE] Characteristic does NOT support notifications or indications.");
          }
        } else {
          Serial.println("[BLE] BP Measurement characteristic NOT found!");
        }
      } else {
        Serial.println("[BLE] BP Service NOT found!");
      }
    } else {
      Serial.println("[BLE] Bonding failed - check passkey");
      pClient->disconnect();
    }
  }
}

void loop() {
  // Check WiFi connection and reconnect if needed
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Connection lost, reconnecting...");
    WiFi.reconnect();
    delay(5000);
    return;
  }

  if (!deviceConnected && targetDevice) {
    Serial.println("[BLE] Attempting connection...");
    connectToDevice();
    delay(5000);
  }

  if (deviceConnected && pBPMeasurementChar) {
    // Optional: Manual reading (usually notifications handle this automatically)
    // Uncomment the lines below if you want to manually read data periodically
    /*
    Serial.println("[BLE] Reading BP Measurement manually...");
    String value = pBPMeasurementChar->readValue();
    Serial.printf("[BLE] BP Raw Data: %s\n", value.c_str());
    */
  }   
  
  if (!connected) {
    Serial.println("🔄 Scanning again...");
    BLEScan* pBLEScan = BLEDevice::getScan();
    pBLEScan->start(5, false);

    if (doConnect) {
      connectToDevice();
    }
  }
  
  delay(5000);
}
