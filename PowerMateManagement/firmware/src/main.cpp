#include <WiFi.h>
#include <WebServer.h>
#include <WiFiUdp.h>
#include <NTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <DNSServer.h>
#include <PubSubClient.h> // Include the MQTT client library

// --- Hardware pins ---
#define RELAY1_PIN 18
#define RELAY2_PIN 19
#define RESET_BUTTON_PIN 0

// --- Access Point settings (only used when no networks available) ---
const char* AP_SSID = "PowerMate-Setup";
const char* AP_PASSWORD = "12345678";

// --- MQTT Broker Settings ---
// IMPORTANT: Replace with your actual MQTT broker details
const char* MQTT_BROKER = "broker.hivemq.com"; // Example: public broker
const int MQTT_PORT = 1883; // Standard unencrypted MQTT port
// For secure MQTT (MQTTS), you would typically use port 8883 and configure SSL/TLS
// For MQTTS, you would also need to include <WiFiClientSecure.h> and use WiFiClientSecure
// For simplicity, this example uses unencrypted MQTT.
const char* MQTT_USER = ""; // Optional: Your MQTT username
const char* MQTT_PASS = ""; // Optional: Your MQTT password

// --- MQTT Topics ---
// Topics are dynamically generated using the deviceId for uniqueness
String MQTT_PUB_STATUS_TOPIC; // Topic to publish device status
String MQTT_SUB_COMMAND_TOPIC; // Topic to subscribe for commands
String MQTT_SUB_TIMER_TOPIC;   // Topic to subscribe for timer settings

// --- Maximum stored networks ---
#define MAX_NETWORKS 10

// --- State variables ---
bool relay1State = false;
bool relay2State = false;
bool relay1ManualOverride = false;
bool relay2ManualOverride = false;
int relay1_on_time = -1;
int relay1_off_time = -1;
int relay2_on_time = -1;
int relay2_off_time = -1;

// --- Services ---
WebServer server(80);
DNSServer dnsServer;
WiFiUDP ntpUDP;
NTPClient timeClient(ntpUDP, "pool.ntp.org", 8 * 3600, 60000);
Preferences preferences;

// WiFiClient for MQTT
WiFiClient espClient;
PubSubClient mqttClient(espClient);

// --- Device info ---
String deviceId = "PowerMate_" + String((uint32_t)ESP.getEfuseMac(), HEX);
String currentSSID = "";
String currentIP = "";
bool isAPMode = false;
bool mqttConnected = false; // Track MQTT connection status

// --- Dynamic network storage ---
struct StoredNetwork {
  String ssid;
  String password;
  bool enabled;
  int priority;
};

StoredNetwork storedNetworks[MAX_NETWORKS];
int networkCount = 0;

// --- Function Prototypes ---
void initializeHardware();
void loadStoredNetworks();
void loadTimerSettings();
void sortNetworksByPriority();
void saveStoredNetworks();
bool connectToAvailableWiFi();
void startAccessPointMode();
void setupWebServer();
void printConnectionInfo();
void handleRoot();
void handleSetupPage();
void handleStatus();
void handleSetRelay();
void handleSetTimer();
void handleClearOverride();
void handleDeviceInfo();
void handleListNetworks();
void handleNetworkScan();
void handleAddNetwork();
void handleRemoveNetwork();
void handleConnectToNetwork();
void handleRestart();
int getCurrentTimeHM();
void saveTimerSettings();
bool isValidTimerPair(int onTime, int offTime);
void checkSchedules();

// MQTT related functions
void mqttCallback(char* topic, byte* payload, unsigned int length);
void reconnectMqtt();
void publishStatusMqtt();

void setup() {
  Serial.begin(115200);
  Serial.println("\n=== PowerMate Zero-Config ===");

  initializeHardware();
  preferences.begin("powermate", false);
  loadStoredNetworks();
  loadTimerSettings();

  // Try to connect to stored networks, fall back to AP mode
  if (!connectToAvailableWiFi()) {
    startAccessPointMode();
  }

  timeClient.begin();
  setupWebServer();

  // Initialize MQTT client
  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);

  // Set MQTT topics based on device ID
  MQTT_PUB_STATUS_TOPIC = "powermate/" + deviceId + "/status";
  MQTT_SUB_COMMAND_TOPIC = "powermate/" + deviceId + "/command";
  MQTT_SUB_TIMER_TOPIC = "powermate/" + deviceId + "/timer";

  Serial.println("=== PowerMate Ready ===");
  printConnectionInfo();
}

void initializeHardware() {
  pinMode(RELAY1_PIN, OUTPUT);
  pinMode(RELAY2_PIN, OUTPUT);
  pinMode(RESET_BUTTON_PIN, INPUT_PULLUP);
  digitalWrite(RELAY1_PIN, HIGH); // Relays are typically active LOW
  digitalWrite(RELAY2_PIN, HIGH);
  Serial.println("Hardware initialized");
}

void loadStoredNetworks() {
  networkCount = preferences.getInt("network_count", 0);

  for (int i = 0; i < networkCount; i++) {
    String ssidKey = "ssid_" + String(i);
    String passKey = "pass_" + String(i);
    String enabledKey = "enabled_" + String(i);
    String priorityKey = "priority_" + String(i);

    storedNetworks[i].ssid = preferences.getString(ssidKey.c_str(), "");
    storedNetworks[i].password = preferences.getString(passKey.c_str(), "");
    storedNetworks[i].enabled = preferences.getBool(enabledKey.c_str(), true);
    storedNetworks[i].priority = preferences.getInt(priorityKey.c_str(), 0);
  }

  sortNetworksByPriority();
  Serial.println("Loaded " + String(networkCount) + " stored networks");
}

void sortNetworksByPriority() {
  for (int i = 0; i < networkCount - 1; i++) {
    for (int j = 0; j < networkCount - i - 1; j++) {
      if (storedNetworks[j].priority < storedNetworks[j + 1].priority) {
        StoredNetwork temp = storedNetworks[j];
        storedNetworks[j] = storedNetworks[j + 1];
        storedNetworks[j + 1] = temp;
      }
    }
  }
}

void saveStoredNetworks() {
  preferences.putInt("network_count", networkCount);

  for (int i = 0; i < networkCount; i++) {
    String ssidKey = "ssid_" + String(i);
    String passKey = "pass_" + String(i);
    String enabledKey = "enabled_" + String(i);
    String priorityKey = "priority_" + String(i);

    preferences.putString(ssidKey.c_str(), storedNetworks[i].ssid);
    preferences.putString(passKey.c_str(), storedNetworks[i].password);
    preferences.putBool(enabledKey.c_str(), storedNetworks[i].enabled);
    preferences.putInt(priorityKey.c_str(), storedNetworks[i].priority);
  }

  Serial.println("Networks saved to memory");
}

bool connectToAvailableWiFi() {
  if (networkCount == 0) {
    Serial.println("No stored networks found");
    return false;
  }

  Serial.println("Scanning for available networks...");
  int n = WiFi.scanNetworks();

  if (n == 0) {
    Serial.println("No networks found in scan");
    return false;
  }

  Serial.println("Found " + String(n) + " networks:");
  for (int i = 0; i < n; i++) {
    Serial.println("   " + WiFi.SSID(i) + " (" + String(WiFi.RSSI(i)) + " dBm)");
  }

  // Try stored networks in priority order
  for (int i = 0; i < networkCount; i++) {
    if (!storedNetworks[i].enabled) continue;

    // Check if this network is available
    for (int j = 0; j < n; j++) {
      if (WiFi.SSID(j) == storedNetworks[i].ssid) {
        Serial.println("Attempting to connect to: " + storedNetworks[i].ssid);

        WiFi.begin(storedNetworks[i].ssid.c_str(), storedNetworks[i].password.c_str());

        int attempts = 0;
        while (WiFi.status() != WL_CONNECTED && attempts < 20) {
          delay(500);
          Serial.print(".");
          attempts++;
        }

        if (WiFi.status() == WL_CONNECTED) {
          currentSSID = WiFi.SSID();
          currentIP = WiFi.localIP().toString();
          isAPMode = false;

          storedNetworks[i].priority++; // Increase priority for successful connection
          saveStoredNetworks();

          Serial.println("\nConnected to: " + currentSSID);
          Serial.println("IP Address: " + currentIP);
          return true;
        } else {
          Serial.println("\nFailed to connect to: " + storedNetworks[i].ssid);
          WiFi.disconnect();
        }
        break; // Stop checking this network if it's found but failed to connect
      }
    }
  }

  Serial.println("Could not connect to any stored network");
  return false;
}

void startAccessPointMode() {
  Serial.println("Starting Access Point mode...");

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASSWORD);

  currentSSID = AP_SSID;
  currentIP = WiFi.softAPIP().toString();
  isAPMode = true;

  dnsServer.start(53, "*", WiFi.softAPIP());

  Serial.println("Access Point started");
  Serial.println("SSID: " + String(AP_SSID));
  Serial.println("Password: " + String(AP_PASSWORD));
  Serial.println("IP: " + currentIP);
}

void setupWebServer() {
  server.onNotFound([]() {
    if (isAPMode) {
      handleSetupPage();
    } else {
      server.send(404, "text/plain", "Not found");
    }
  });

  server.on("/", []() {
    if (isAPMode) {
      handleSetupPage();
    } else {
      handleRoot();
    }
  });

  server.on("/setup", handleSetupPage);
  server.on("/status", handleStatus);
  server.on("/set", handleSetRelay);
  server.on("/settimer", handleSetTimer);
  server.on("/clearoverride", handleClearOverride);
  server.on("/info", handleDeviceInfo);
  server.on("/networks", handleListNetworks);
  server.on("/scan", handleNetworkScan);
  server.on("/addnetwork", handleAddNetwork);
  server.on("/removenetwork", handleRemoveNetwork);
  server.on("/connect", handleConnectToNetwork);
  server.on("/restart", handleRestart);

  server.begin();
  Serial.println("Web server started on port 80");
}

void printConnectionInfo() {
  Serial.println("=== Connection Info ===");
  Serial.println("Device ID: " + deviceId);
  Serial.println("Network: " + currentSSID);
  Serial.println("IP: " + currentIP);
  Serial.println("MAC: " + WiFi.macAddress());
  if (!isAPMode) {
    Serial.println("RSSI: " + String(WiFi.RSSI()) + " dBm");
  }
  Serial.println("Web Interface: http://" + currentIP);
  Serial.println("=======================");
}

void handleRoot() {
  String html = "<!DOCTYPE html><html><head>";
  html += "<title>PowerMate Controller</title>";
  html += "<meta name='viewport' content='width=device-width, initial-scale=1'>";
  html += "<style>";
  html += "body{font-family:Arial;margin:0;background:#f0f0f0;}";
  html += ".container{max-width:800px;margin:20px auto;background:white;border-radius:10px;box-shadow:0 2px 10px rgba(0,0,0,0.1);}";
  html += ".header{background:#2196F3;color:white;padding:20px;border-radius:10px 10px 0 0;text-align:center;}";
  html += ".content{padding:20px;}";
  html += ".card{background:#f5f5f5;padding:15px;margin:15px 0;border-radius:5px;}";
  html += "button{background:#2196F3;color:white;padding:10px 20px;border:none;border-radius:5px;margin:5px;cursor:pointer;}";
  html += "button:hover{background:#1976D2;}";
  html += ".status{margin:10px 0;padding:10px;background:#fff;border-radius:5px;border:1px solid #ddd;}";
  html += ".mqtt-status{font-size:0.9em;color:#555;}"; // Style for MQTT status
  html += "</style></head><body>";

  html += "<div class='container'>";
  html += "<div class='header'>";
  html += "<h1>🔌 PowerMate Controller</h1>";
  html += "<p>Device ID: " + deviceId + "</p>";
  html += "</div>";

  html += "<div class='content'>";
  html += "<div class='card'>";
  html += "<h3>📡 Current Connection</h3>";
  html += "<strong>Network:</strong> " + currentSSID + "<br>";
  html += "<strong>IP:</strong> " + currentIP + "<br>";
  if (!isAPMode) {
    html += "<strong>Signal:</strong> " + String(WiFi.RSSI()) + " dBm<br>";
    html += "<span class='mqtt-status' id='mqttStatus'>MQTT: Connecting...</span>"; // MQTT status display
  }
  html += "</div>";

  html += "<div class='card'>";
  html += "<h3>⚡ Relay Status</h3>";
  html += "<div class='status' id='status'>Loading...</div>";
  html += "<button onclick='updateStatus()'>Refresh Status</button>";
  html += "<button onclick='location.href=\"/setup\"'>⚙️ Network Settings</button>";
  html += "</div>";

  html += "</div></div>";

  html += "<script>";
  html += "function updateStatus(){";
  html += "fetch('/status').then(r=>r.json()).then(d=>{";
  html += "let time=Math.floor(d.time/100)+':'+(d.time%100<10?'0':'')+(d.time%100);";
  html += "document.getElementById('status').innerHTML=";
  html += "'<strong>Current Time:</strong> '+time+'<br>'";
  html += "+'<strong>Relay 1:</strong> '+(d.r1?'ON':'OFF')+(d.r1_override?' (OVERRIDE)':'')+'<br>'";
  html += "+'<strong>Relay 2:</strong> '+(d.r2?'ON':'OFF')+(d.r2_override?' (OVERRIDE)':'');";
  // Update MQTT status on the web page
  html += "document.getElementById('mqttStatus').innerText = 'MQTT: ' + (d.mqtt_connected ? 'Connected' : 'Disconnected');";
  html += "}).catch(e=>document.getElementById('status').innerHTML='Error loading status');}";
  html += "updateStatus();setInterval(updateStatus,5000);";
  html += "</script></body></html>";

  server.send(200, "text/html", html);
}

void handleSetupPage() {
  String html = "<!DOCTYPE html><html><head>";
  html += "<title>PowerMate Setup</title>";
  html += "<meta name='viewport' content='width=device-width, initial-scale=1'>";
  html += "<style>";
  html += "body{font-family:Arial;margin:0;background:#1976D2;color:white;text-align:center;padding:20px;}";
  html += ".container{max-width:500px;margin:0 auto;background:white;color:#333;border-radius:10px;padding:30px;box-shadow:0 4px 20px rgba(0,0,0,0.3);}";
  html += "h1{color:#1976D2;margin-bottom:20px;}";
  html += "input,select{width:100%;padding:12px;margin:10px 0;border:1px solid #ddd;border-radius:5px;box-sizing:border-box;}";
  html += "button{width:100%;background:#1976D2;color:white;padding:12px;border:none;border-radius:5px;margin:10px 0;cursor:pointer;font-size:16px;}";
  html += "button:hover{background:#1565C0;}";
  html += ".network-item{background:#f5f5f5;padding:10px;margin:5px 0;border-radius:5px;text-align:left;cursor:pointer;}";
  html += ".network-item:hover{background:#e0e0e0;}";
  html += ".status{margin:15px 0;padding:10px;border-radius:5px;}";
  html += ".success{background:#c8e6c9;color:#2e7d32;}";
  html += ".error{background:#ffcdd2;color:#c62828;}";
  html += ".info{background:#e1f5fe;color:#0277bd;}";
  html += "</style></head><body>";

  html += "<div class='container'>";
  html += "<h1>🔌 PowerMate Setup</h1>";

  if (isAPMode) {
    html += "<div class='info'>Device ID: " + deviceId + "</div>";
    html += "<p>Connect your PowerMate to WiFi to get started!</p>";

    html += "<h3>Available Networks</h3>";
    html += "<div id='networkList'>Click 'Scan Networks' to find available WiFi networks</div>";
    html += "<button onclick='scanNetworks()'>🔍 Scan Networks</button>";

    html += "<h3>Or Enter Network Manually</h3>";
    html += "<input type='text' id='ssid' placeholder='WiFi Network Name (SSID)'>";
    html += "<input type='password' id='password' placeholder='WiFi Password'>";
    html += "<button onclick='addNetwork()'>➕ Add & Connect</button>";

    html += "<div id='status'></div>";

    html += "<h3>Stored Networks</h3>";
    html += "<div id='storedNetworks'>Loading...</div>";
    html += "<button onclick='loadStoredNetworks()'>🔄 Refresh</button>";
  } else {
    html += "<div class='success'>✅ Connected to: " + currentSSID + "</div>";
    html += "<div class='info'>IP Address: " + currentIP + "</div>";
    html += "<button onclick='location.href=\"/\"'>📱 Go to Control Panel</button>";
  }

  html += "</div>";

  html += "<script>";
  html += "function showStatus(msg, type='info'){";
  html += "document.getElementById('status').innerHTML='<div class=\"'+type+'\">'+msg+'</div>';";
  html += "}";

  html += "function scanNetworks(){";
  html += "showStatus('Scanning for networks...', 'info');";
  html += "fetch('/scan').then(r=>r.json()).then(data=>{";
  html += "let html='';";
  html += "data.networks.forEach(n=>{";
  html += "html+='<div class=\"network-item\" onclick=\"selectNetwork(\\''+n.ssid+'\\')\">';";
  html += "html+='<strong>'+n.ssid+'</strong><br>';";
  html += "html+='Signal: '+n.rssi+' dBm | '+n.encryption;";
  html += "html+='</div>';";
  html += "});";
  html += "document.getElementById('networkList').innerHTML=html;";
  html += "showStatus('Found '+data.networks.length+' networks', 'success');";
  html += "}).catch(e=>{showStatus('Scan failed', 'error');});";
  html += "}";

  html += "function selectNetwork(ssid){";
  html += "document.getElementById('ssid').value=ssid;";
  html += "document.getElementById('password').focus();";
  html += "}";

  html += "function addNetwork(){";
  html += "const ssid=document.getElementById('ssid').value;";
  html += "const password=document.getElementById('password').value;";
  html += "if(!ssid){showStatus('Please enter network name', 'error');return;}";
  html += "showStatus('Adding network and connecting...', 'info');";
  html += "fetch('/addnetwork?ssid='+encodeURIComponent(ssid)+'&password='+encodeURIComponent(password))";
  html += ".then(r=>r.json()).then(data=>{";
  html += "if(data.status=='added'||data.status=='updated'){";
  html += "showStatus('Network added! Attempting to connect...', 'success');";
  html += "setTimeout(connectToNetwork, 2000);";
  html += "}else{";
  html += "showStatus('Failed to add network: '+data.error, 'error');";
  html += "}";
  html += "}).catch(e=>{showStatus('Request failed', 'error');});";
  html += "}";

  html += "function connectToNetwork(){";
  html += "fetch('/connect').then(r=>r.json()).then(data=>{";
  html += "if(data.connected){";
  html += "showStatus('Connected successfully! IP: '+data.ip, 'success');";
  html += "setTimeout(()=>{location.href='http://'+data.ip;}, 3000);";
  html += "}else{";
  html += "showStatus('Connection failed. Check password and try again.', 'error');";
  html += "}";
  html += "}).catch(e=>{showStatus('Connection check failed', 'error');});";
  html += "}";

  html += "function loadStoredNetworks(){";
  html += "fetch('/networks').then(r=>r.json()).then(data=>{";
  html += "let html='';";
  html += "if(data.stored_networks.length==0){";
  html += "html='<div class=\"info\">No stored networks</div>';";
  html += "}else{";
  html += "data.stored_networks.forEach(n=>{";
  html += "html+='<div class=\"network-item\">'+n.ssid+' (Priority: '+n.priority+')</div>';";
  html += "});";
  html += "}";
  html += "document.getElementById('storedNetworks').innerHTML=html;";
  html += "}).catch(e=>{document.getElementById('storedNetworks').innerHTML='<div class=\"error\">Failed to load</div>';});";
  html += "}";

  html += "loadStoredNetworks();";
  html += "</script></body></html>";

  server.send(200, "text/html", html);
}

void handleStatus() {
  DynamicJsonDocument doc(1024);

  // Relay states
  doc["r1"] = relay1State;
  doc["r2"] = relay2State;
  doc["time"] = getCurrentTimeHM();
  doc["r1_on"] = relay1_on_time;
  doc["r1_off"] = relay1_off_time;
  doc["r2_on"] = relay2_on_time;
  doc["r2_off"] = relay2_off_time;
  doc["r1_override"] = relay1ManualOverride;
  doc["r2_override"] = relay2ManualOverride;

  // Network info
  doc["device_id"] = deviceId;
  doc["ssid"] = currentSSID;
  doc["ip"] = currentIP;
  doc["mac"] = WiFi.macAddress();
  doc["uptime"] = millis() / 1000;
  doc["is_ap_mode"] = isAPMode;
  doc["mqtt_connected"] = mqttClient.connected(); // Add MQTT connection status

  if (!isAPMode) {
    doc["rssi"] = WiFi.RSSI();
    doc["connected"] = (WiFi.status() == WL_CONNECTED);
  }

  String response;
  serializeJson(doc, response);
  server.send(200, "application/json", response);
}

void handleSetRelay() {
  int relay = server.arg("relay").toInt();
  bool state = server.arg("state").toInt() == 1;
  String overrideStr = server.arg("override");
  bool override = (overrideStr == "true");

  if (relay == 1) {
    digitalWrite(RELAY1_PIN, state ? LOW : HIGH); // Relays typically active LOW
    relay1State = state;
    relay1ManualOverride = override;
    Serial.printf("Relay 1 set to %s (Override: %s)\n", state ? "ON" : "OFF", override ? "True" : "False");
  } else if (relay == 2) {
    digitalWrite(RELAY2_PIN, state ? LOW : HIGH); // Relays typically active LOW
    relay2State = state;
    relay2ManualOverride = override;
    Serial.printf("Relay 2 set to %s (Override: %s)\n", state ? "ON" : "OFF", override ? "True" : "False");
  }

  publishStatusMqtt(); // Publish updated status via MQTT
  handleStatus(); // Send JSON response to web client
}

void handleSetTimer() {
  int relay = server.arg("relay").toInt();
  int on_time = server.arg("on").toInt();
  int off_time = server.arg("off").toInt();

  // Keep compatibility with app versions that used 0,0 to disable a timer.
  if (on_time == 0 && off_time == 0) {
    on_time = -1;
    off_time = -1;
  }

  if ((relay != 1 && relay != 2) || !isValidTimerPair(on_time, off_time)) {
    server.send(400, "application/json", "{\"error\":\"Invalid relay or timer. Use -1,-1 to disable.\"}");
    return;
  }

  if (relay == 1) {
    relay1_on_time = on_time;
    relay1_off_time = off_time;
    relay1ManualOverride = false; // Clear override when setting timer
    Serial.printf("Relay 1 timer set: ON %d, OFF %d\n", on_time, off_time);
  } else if (relay == 2) {
    relay2_on_time = on_time;
    relay2_off_time = off_time;
    relay2ManualOverride = false; // Clear override when setting timer
    Serial.printf("Relay 2 timer set: ON %d, OFF %d\n", on_time, off_time);
  }

  saveTimerSettings();
  publishStatusMqtt(); // Publish updated status via MQTT
  server.send(200, "application/json", "{\"status\":\"timer updated\"}");
}

void handleClearOverride() {
  int relay = server.arg("relay").toInt();
  if (relay == 1) {
    relay1ManualOverride = false;
    Serial.println("Relay 1 override cleared");
  } else if (relay == 2) {
    relay2ManualOverride = false;
    Serial.println("Relay 2 override cleared");
  }
  publishStatusMqtt(); // Publish updated status via MQTT
  server.send(200, "application/json", "{\"status\":\"override cleared\"}");
}

void handleDeviceInfo() {
  DynamicJsonDocument doc(1024);
  doc["device_id"] = deviceId;
  doc["device_name"] = "PowerMate Controller";
  doc["ip"] = currentIP;
  doc["ssid"] = currentSSID;
  doc["mac"] = WiFi.macAddress();
  doc["version"] = "2.0.0";
  doc["type"] = "relay_controller";
  doc["relay_count"] = 2;
  doc["uptime"] = millis() / 1000;
  doc["free_heap"] = ESP.getFreeHeap();
  doc["is_ap_mode"] = isAPMode;
  doc["mqtt_connected"] = mqttClient.connected(); // Add MQTT connection status

  if (!isAPMode) {
    doc["rssi"] = WiFi.RSSI();
  }

  String response;
  serializeJson(doc, response);
  server.send(200, "application/json", response);
}

void handleListNetworks() {
  DynamicJsonDocument doc(2048);
  JsonArray networks = doc.createNestedArray("stored_networks");

  for (int i = 0; i < networkCount; i++) {
    JsonObject network = networks.createNestedObject();
    network["id"] = i;
    network["ssid"] = storedNetworks[i].ssid;
    network["enabled"] = storedNetworks[i].enabled;
    network["priority"] = storedNetworks[i].priority;
  }

  doc["current_ssid"] = currentSSID;
  doc["is_ap_mode"] = isAPMode;
  doc["count"] = networkCount;

  String response;
  serializeJson(doc, response);
  server.send(200, "application/json", response);
}

void handleNetworkScan() {
  DynamicJsonDocument doc(2048);
  JsonArray networks = doc.createNestedArray("networks");

  int n = WiFi.scanNetworks();
  for (int i = 0; i < n; i++) {
    JsonObject network = networks.createNestedObject();
    network["ssid"] = WiFi.SSID(i);
    network["rssi"] = WiFi.RSSI(i);
    network["encryption"] = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN) ? "Open" : "Secured";
  }

  String response;
  serializeJson(doc, response);
  server.send(200, "application/json", response);
}

void handleAddNetwork() {
  String ssid = server.arg("ssid");
  String password = server.arg("password");

  if (ssid.length() == 0) {
    server.send(400, "application/json", "{\"error\":\"SSID required\"}");
    return;
  }

  if (networkCount >= MAX_NETWORKS) {
    server.send(400, "application/json", "{\"error\":\"Maximum networks reached\"}");
    return;
  }

  // Check if network already exists
  for (int i = 0; i < networkCount; i++) {
    if (storedNetworks[i].ssid == ssid) {
      storedNetworks[i].password = password;
      storedNetworks[i].enabled = true;
      saveStoredNetworks();
      server.send(200, "application/json", "{\"status\":\"updated\"}");
      return;
    }
  }

  // Add new network
  storedNetworks[networkCount].ssid = ssid;
  storedNetworks[networkCount].password = password;
  storedNetworks[networkCount].enabled = true;
  storedNetworks[networkCount].priority = 1; // New networks start with base priority
  networkCount++;

  saveStoredNetworks();
  server.send(200, "application/json", "{\"status\":\"added\"}");
}

void handleRemoveNetwork() {
  int id = server.arg("id").toInt();

  if (id < 0 || id >= networkCount) {
    server.send(400, "application/json", "{\"error\":\"Invalid network ID\"}");
    return;
  }

  // Shift networks down
  for (int i = id; i < networkCount - 1; i++) {
    storedNetworks[i] = storedNetworks[i + 1];
  }
  networkCount--;

  saveStoredNetworks();
  server.send(200, "application/json", "{\"status\":\"removed\"}");
}

void handleConnectToNetwork() {
  if (networkCount == 0) {
    server.send(400, "application/json", "{\"error\":\"No networks stored\"}");
    return;
  }

  WiFi.mode(WIFI_STA);
  bool connected = connectToAvailableWiFi();

  if (connected) {
    server.send(200, "application/json", "{\"connected\":true,\"ip\":\"" + currentIP + "\",\"ssid\":\"" + currentSSID + "\"}");
  } else {
    startAccessPointMode();
    server.send(200, "application/json", "{\"connected\":false}");
  }
}

void handleRestart() {
  server.send(200, "text/html", "<html><body><h2>Restarting device...</h2></body></html>");
  delay(2000);
  ESP.restart();
}

int getCurrentTimeHM() {
  timeClient.update(); // Ensure time is updated before getting it
  int hour = timeClient.getHours();
  int minute = timeClient.getMinutes();
  return hour * 100 + minute;
}

void saveTimerSettings() {
  preferences.putInt("r1_on", relay1_on_time);
  preferences.putInt("r1_off", relay1_off_time);
  preferences.putInt("r2_on", relay2_on_time);
  preferences.putInt("r2_off", relay2_off_time);
  Serial.println("Timer settings saved.");
}

bool isValidTimerPair(int onTime, int offTime) {
  // A pair of -1 values is the explicit disabled-timer sentinel.
  if (onTime == -1 && offTime == -1) return true;
  if (onTime < 0 || offTime < 0 || onTime > 2359 || offTime > 2359) return false;

  int onHour = onTime / 100;
  int onMinute = onTime % 100;
  int offHour = offTime / 100;
  int offMinute = offTime % 100;
  return onHour <= 23 && onMinute <= 59 && offHour <= 23 && offMinute <= 59;
}

void loadTimerSettings() {
  relay1_on_time = preferences.getInt("r1_on", -1);
  relay1_off_time = preferences.getInt("r1_off", -1);
  relay2_on_time = preferences.getInt("r2_on", -1);
  relay2_off_time = preferences.getInt("r2_off", -1);

  // Older app builds used 0,0 to mean "disabled"; migrate those saved pairs.
  bool migratedLegacyDisabledTimer = false;
  if (relay1_on_time == 0 && relay1_off_time == 0) {
    relay1_on_time = -1;
    relay1_off_time = -1;
    migratedLegacyDisabledTimer = true;
  }
  if (relay2_on_time == 0 && relay2_off_time == 0) {
    relay2_on_time = -1;
    relay2_off_time = -1;
    migratedLegacyDisabledTimer = true;
  }

  // Ignore corrupt or partially written timer pairs rather than activating them.
  if (!isValidTimerPair(relay1_on_time, relay1_off_time)) {
    relay1_on_time = -1;
    relay1_off_time = -1;
  }
  if (!isValidTimerPair(relay2_on_time, relay2_off_time)) {
    relay2_on_time = -1;
    relay2_off_time = -1;
  }

  if (migratedLegacyDisabledTimer) {
    saveTimerSettings();
  }

  Serial.println("Loaded saved timer settings");
}

void checkSchedules() {
  int now = getCurrentTimeHM();

  // Relay 1
  if (!relay1ManualOverride && relay1_on_time != -1 && relay1_off_time != -1) {
    bool shouldBeOn = (relay1_on_time < relay1_off_time)
      ? (now >= relay1_on_time && now < relay1_off_time)
      : (now >= relay1_on_time || now < relay1_off_time);

    if (shouldBeOn != relay1State) {
      digitalWrite(RELAY1_PIN, shouldBeOn ? LOW : HIGH);
      relay1State = shouldBeOn;
      Serial.printf("Relay 1 scheduled to %s\n", shouldBeOn ? "ON" : "OFF");
      publishStatusMqtt(); // Publish status change
    }
  }

  // Relay 2
  if (!relay2ManualOverride && relay2_on_time != -1 && relay2_off_time != -1) {
    bool shouldBeOn = (relay2_on_time < relay2_off_time)
      ? (now >= relay2_on_time && now < relay2_off_time)
      : (now >= relay2_on_time || now < relay2_off_time);

    if (shouldBeOn != relay2State) {
      digitalWrite(RELAY2_PIN, shouldBeOn ? LOW : HIGH);
      relay2State = shouldBeOn;
      Serial.printf("Relay 2 scheduled to %s\n", shouldBeOn ? "ON" : "OFF");
      publishStatusMqtt(); // Publish status change
    }
  }
}

// --- MQTT Functions ---

// Callback function for MQTT messages
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  Serial.print("Message arrived [");
  Serial.print(topic);
  Serial.print("] ");
  String message;
  for (int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  Serial.println(message);

  DynamicJsonDocument doc(512);
  DeserializationError error = deserializeJson(doc, message);

  if (error) {
    Serial.print(F("deserializeJson() failed: "));
    Serial.println(error.f_str());
    return;
  }

  // Handle commands (e.g., set relay state)
  if (String(topic) == MQTT_SUB_COMMAND_TOPIC) {
    if (doc.containsKey("relay") && doc.containsKey("state")) {
      int relay = doc["relay"].as<int>();
      bool state = doc["state"].as<bool>();
      bool override = doc.containsKey("override") ? doc["override"].as<bool>() : true; // Default to override if not specified

      if (relay == 1) {
        digitalWrite(RELAY1_PIN, state ? LOW : HIGH);
        relay1State = state;
        relay1ManualOverride = override;
        Serial.printf("MQTT: Relay 1 set to %s (Override: %s)\n", state ? "ON" : "OFF", override ? "True" : "False");
      } else if (relay == 2) {
        digitalWrite(RELAY2_PIN, state ? LOW : HIGH);
        relay2State = state;
        relay2ManualOverride = override;
        Serial.printf("MQTT: Relay 2 set to %s (Override: %s)\n", state ? "ON" : "OFF", override ? "True" : "False");
      }
      publishStatusMqtt(); // Publish updated status
    } else if (doc.containsKey("clear_override")) {
      int relay = doc["clear_override"].as<int>();
      if (relay == 1) {
        relay1ManualOverride = false;
        Serial.println("MQTT: Relay 1 override cleared");
      } else if (relay == 2) {
        relay2ManualOverride = false;
        Serial.println("MQTT: Relay 2 override cleared");
      }
      publishStatusMqtt(); // Publish updated status
    }
  }
  // Handle timer settings
  else if (String(topic) == MQTT_SUB_TIMER_TOPIC) {
    if (doc.containsKey("relay") && doc.containsKey("on") && doc.containsKey("off")) {
      int relay = doc["relay"].as<int>();
      int on_time = doc["on"].as<int>();
      int off_time = doc["off"].as<int>();

      if (on_time == 0 && off_time == 0) {
        on_time = -1;
        off_time = -1;
      }

      if ((relay != 1 && relay != 2) || !isValidTimerPair(on_time, off_time)) {
        return;
      }

      if (relay == 1) {
        relay1_on_time = on_time;
        relay1_off_time = off_time;
        relay1ManualOverride = false; // Clear override when setting timer
        Serial.printf("MQTT: Relay 1 timer set: ON %d, OFF %d\n", on_time, off_time);
      } else if (relay == 2) {
        relay2_on_time = on_time;
        relay2_off_time = off_time;
        relay2ManualOverride = false; // Clear override when setting timer
        Serial.printf("MQTT: Relay 2 timer set: ON %d, OFF %d\n", on_time, off_time);
      }
      saveTimerSettings();
      publishStatusMqtt(); // Publish updated status
    }
  }
}

// Function to connect or reconnect to MQTT broker
void reconnectMqtt() {
  // Loop until we're reconnected
  while (!mqttClient.connected()) {
    Serial.print("Attempting MQTT connection...");
    // Create a random client ID
    String clientId = "ESP32Client-" + String(random(0xffff), HEX);
    // Attempt to connect
    if (mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASS)) {
      Serial.println("connected");
      mqttConnected = true;
      // Once connected, publish an announcement and subscribe to topics
      mqttClient.publish(MQTT_PUB_STATUS_TOPIC.c_str(), "{\"status\":\"online\"}");
      mqttClient.subscribe(MQTT_SUB_COMMAND_TOPIC.c_str());
      mqttClient.subscribe(MQTT_SUB_TIMER_TOPIC.c_str());
      Serial.print("Subscribed to: "); Serial.println(MQTT_SUB_COMMAND_TOPIC);
      Serial.print("Subscribed to: "); Serial.println(MQTT_SUB_TIMER_TOPIC);
      publishStatusMqtt(); // Publish initial status after connecting
    } else {
      Serial.print("failed, rc=");
      Serial.print(mqttClient.state());
      Serial.println(" try again in 5 seconds");
      mqttConnected = false;
      // Wait 5 seconds before retrying
      delay(5000);
    }
  }
}

// Function to publish current device status to MQTT
void publishStatusMqtt() {
  if (mqttClient.connected()) {
    DynamicJsonDocument doc(512);
    doc["device_id"] = deviceId;
    doc["r1"] = relay1State;
    doc["r2"] = relay2State;
    doc["time"] = getCurrentTimeHM();
    doc["r1_on"] = relay1_on_time;
    doc["r1_off"] = relay1_off_time;
    doc["r2_on"] = relay2_on_time;
    doc["r2_off"] = relay2_off_time;
    doc["r1_override"] = relay1ManualOverride;
    doc["r2_override"] = relay2ManualOverride;
    doc["ssid"] = currentSSID;
    doc["ip"] = currentIP;
    doc["rssi"] = WiFi.RSSI();
    doc["uptime"] = millis() / 1000;

    String jsonString;
    serializeJson(doc, jsonString);
    mqttClient.publish(MQTT_PUB_STATUS_TOPIC.c_str(), jsonString.c_str());
    Serial.print("Published status to MQTT: ");
    Serial.println(jsonString);
  } else {
    Serial.println("MQTT client not connected, cannot publish status.");
  }
}


void loop() {
  if (isAPMode) {
    dnsServer.processNextRequest();
  }

  server.handleClient();

  if (!isAPMode) {
    // Keep time client updated
    timeClient.update();

    // Check MQTT connection and reconnect if necessary
    if (!mqttClient.connected()) {
      reconnectMqtt();
    }
    mqttClient.loop(); // Process incoming MQTT messages and maintain connection

    // Check WiFi connection
    static unsigned long lastWiFiCheck = 0;
    if (millis() - lastWiFiCheck > 30000) { // Check every 30 seconds
      lastWiFiCheck = millis();
      if (WiFi.status() != WL_CONNECTED) {
        Serial.println("WiFi disconnected - attempting reconnect");
        if (!connectToAvailableWiFi()) {
          startAccessPointMode(); // Fallback to AP mode if no WiFi
        }
      }
    }

    // Check schedules
    static unsigned long lastScheduleCheck = 0;
    if (millis() - lastScheduleCheck > 10000) { // Check every 10 seconds
      lastScheduleCheck = millis();
      checkSchedules();
    }

    // Periodically publish status via MQTT
    static unsigned long lastMqttPublish = 0;
    if (millis() - lastMqttPublish > 60000) { // Publish every 60 seconds
      lastMqttPublish = millis();
      publishStatusMqtt();
    }
  }

  // Reset button clears all networks (hold for 5 seconds)
  static unsigned long resetPressed = 0;
  if (digitalRead(RESET_BUTTON_PIN) == LOW) {
    if (resetPressed == 0) resetPressed = millis();
    else if (millis() - resetPressed > 5000) {
      Serial.println("Reset - clearing all networks");
      preferences.clear();
      ESP.restart();
    }
  } else {
    resetPressed = 0;
  }
}