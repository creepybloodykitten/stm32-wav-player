#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>

#include "secrets.h"

// Подставляем данные из secrets.h
const char* ssid             = SECRET_WIFI_SSID;
const char* password         = SECRET_WIFI_PASS;
const char* mqtt_broker      = SECRET_MQTT_BROKER;
const int   mqtt_port        = SECRET_MQTT_PORT;
const char* mqtt_username    = SECRET_MQTT_USER;
const char* mqtt_password    = SECRET_MQTT_PASS;

const char* topic_cmd        = SECRET_MQTT_TOPIC_CMD;
const char* topic_status     = SECRET_MQTT_TOPIC_STATUS;
const char* topic_tracklist  = SECRET_MQTT_TOPIC_TRACKLIST;
const char* topic_heartbeat  = SECRET_MQTT_TOPIC_HEARTBEAT;

// UART пины для связи со STM32
#define STM32_RX_PIN 21 // прием от STM32 (подключать к PA9 USART1_TX)
#define STM32_TX_PIN 22 // передача в STM32 (подключать к PA10 USART1_RX)

WiFiClientSecure espClient;
PubSubClient client(espClient);

unsigned long lastReconnectAttempt = 0;

// Буфер для сбора строк от STM32
String stmRxBuffer = "";

// Переменные для сборки JSON списка треков
bool collectingTrackList = false;
String trackListJson = "";
bool firstTrackInList = true;

// Экранирование спецсимволов JSON с сохранением валидного UTF-8 и конвертацией одиночных символов CP850
String escapeJsonString(const String& input) {
  String out = "";
  out.reserve(input.length() + 16);
  unsigned int i = 0;
  unsigned int len = input.length();

  while (i < len) {
    uint8_t c = (uint8_t)input[i];

    if (c == '"') {
      out += "\\\"";
      i++;
    } else if (c == '\\') {
      out += "\\\\";
      i++;
    } else if (c == '\r' || c == '\n') {
      // игнорируем переводы строк в метаданных
      i++;
    } else if (c < 0x80) {
      // Стандартный ASCII (0-127)
      out += (char)c;
      i++;
    } else {
      // Проверяем: не является ли это началом валидной последовательности UTF-8?
      // 2-байтовый UTF-8: 110xxxxx 10xxxxxx (0xC2..0xDF 0x80..0xBF, например русские буквы 0xD0.. 0xD1..)
      if (c >= 0xC2 && c <= 0xDF && (i + 1 < len)) {
        uint8_t c2 = (uint8_t)input[i + 1];
        if ((c2 & 0xC0) == 0x80) {
          out += (char)c;
          out += (char)c2;
          i += 2;
          continue;
        }
      }
      // 3-байтовый UTF-8: 1110xxxx 10xxxxxx 10xxxxxx (0xE0..0xEF)
      else if (c >= 0xE0 && c <= 0xEF && (i + 2 < len)) {
        uint8_t c2 = (uint8_t)input[i + 1];
        uint8_t c3 = (uint8_t)input[i + 2];
        if (((c2 & 0xC0) == 0x80) && ((c3 & 0xC0) == 0x80)) {
          out += (char)c;
          out += (char)c2;
          out += (char)c3;
          i += 3;
          continue;
        }
      }

      // Это одиночный OEM / CP850 символ (например, из имени файла DOS)! Конвертируем в UTF-8
      if (c == 0x82) { out += "\xC3\xA9"; }       // é
      else if (c == 0x81) { out += "\xC3\xBC"; } // ü
      else if (c == 0x84) { out += "\xC3\xA4"; } // ä
      else if (c == 0x85) { out += "\xC3\xA0"; } // à
      else if (c == 0x87) { out += "\xC3\xA7"; } // ç
      else if (c == 0x88) { out += "\xC3\xAA"; } // ê
      else if (c == 0x89) { out += "\xC3\xAB"; } // ë
      else if (c == 0x8A) { out += "\xC3\xA8"; } // è
      else if (c == 0x8B) { out += "\xC3\xAF"; } // ï
      else if (c == 0x8C) { out += "\xC3\xAE"; } // î
      else if (c == 0x90) { out += "\xC3\x89"; } // É
      else if (c == 0x94) { out += "\xC3\xB6"; } // ö
      else if (c == 0x96) { out += "\xC3\xBB"; } // û
      else if (c == 0x97) { out += "\xC3\xB9"; } // ù
      else if (c == 0x9A) { out += "\xC3\x9C"; } // Ü
      else if (c == 0x99) { out += "\xC3\x96"; } // Ö
      else if (c == 0x8E) { out += "\xC3\x84"; } // Ä
      else {
        // Fallback: безопасное кодирование
        out += (char)(0xC0 | (c >> 6));
        out += (char)(0x80 | (c & 0x3F));
      }
      i++;
    }
  }
  return out;
}

// Парсинг JSON-подобного значения по ключу (без тяжелых внешних библиотек)
String extractJsonValue(const String& json, const String& key) {
  String searchKey = "\"" + key + "\"";
  int keyPos = json.indexOf(searchKey);
  if (keyPos == -1) return "";

  int colonPos = json.indexOf(':', keyPos + searchKey.length());
  if (colonPos == -1) return "";

  int start = colonPos + 1;
  while (start < (int)json.length() && (json[start] == ' ' || json[start] == '\t')) {
    start++;
  }

  if (start >= (int)json.length()) return "";

  if (json[start] == '"') {
    // Строковое значение
    int endQuote = json.indexOf('"', start + 1);
    if (endQuote != -1) {
      return json.substring(start + 1, endQuote);
    }
  } else {
    // Числовое или булево значение
    int end = start;
    while (end < (int)json.length() && json[end] != ',' && json[end] != '}' && json[end] != ' ' && json[end] != '\r' && json[end] != '\n') {
      end++;
    }
    return json.substring(start, end);
  }
  return "";
}

// Обработка входящих команд от брокера
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String message = "";
  message.reserve(length + 1);
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }

  Serial.print("[MQTT] Входящее в [");
  Serial.print(topic);
  Serial.print("]: ");
  Serial.println(message);

  // Проверяем, является ли сообщение JSON объектом
  if (message.startsWith("{") && message.endsWith("}")) {
    String cmd = extractJsonValue(message, "cmd");

    if (cmd == "play") {
      String track = extractJsonValue(message, "track");
      if (track.length() == 0) track = extractJsonValue(message, "index");
      if (track.length() > 0) {
        Serial2.print("play ");
        Serial2.println(track);
      }
    } else if (cmd == "resume" || cmd == "pp") {
      Serial2.println("pp");
    } else if (cmd == "pause") {
      Serial2.println("pause");
    } else if (cmd == "next") {
      Serial2.println("next");
    } else if (cmd == "prev") {
      Serial2.println("prev");
    } else if (cmd == "set_volume" || cmd == "vol") {
      String vol = extractJsonValue(message, "volume");
      if (vol.length() == 0) vol = extractJsonValue(message, "value");
      if (vol.length() > 0) {
        Serial2.print("vol ");
        Serial2.println(vol);
      }
    } else if (cmd == "seek") {
      String sec = extractJsonValue(message, "position_sec");
      if (sec.length() == 0) sec = extractJsonValue(message, "pos");
      if (sec.length() > 0) {
        Serial2.print("seek ");
        Serial2.println(sec);
      }
    } else if (cmd == "get_status") {
      Serial2.println("get_status");
    } else if (cmd == "get_list") {
      Serial2.println("get_list");
    } else {
      // Неизвестная команда внутри JSON - пересылаем cmd напрямую
      if (cmd.length() > 0) {
        Serial2.println(cmd);
      }
    }
  } else {
    // Обычная текстовая команда (например, из отладочной консоли)
    Serial2.println(message);
  }
}

// Парсинг строки статуса от STM32 и публикация в MQTT
// Формат: #STATUS:<PLAYING|PAUSED|STOPPED>|id=%d|pos=%lu|dur=%lu|vol=%u|%s|%s
void handleStmStatus(const String& line) {
  int firstPipe = line.indexOf('|');
  if (firstPipe == -1) return;

  String state = line.substring(8, firstPipe);
  state.toLowerCase();

  String rest = line.substring(firstPipe + 1);

  // Разбиваем оставшуюся строку по символу '|'
  int p1 = rest.indexOf('|');
  int p2 = (p1 != -1) ? rest.indexOf('|', p1 + 1) : -1;
  int p3 = (p2 != -1) ? rest.indexOf('|', p2 + 1) : -1;
  int p4 = (p3 != -1) ? rest.indexOf('|', p3 + 1) : -1;
  int p5 = (p4 != -1) ? rest.indexOf('|', p4 + 1) : -1;

  String idPart   = (p1 != -1) ? rest.substring(0, p1) : "";
  String posPart  = (p2 != -1) ? rest.substring(p1 + 1, p2) : "";
  String durPart  = (p3 != -1) ? rest.substring(p2 + 1, p3) : "";
  String volPart  = (p4 != -1) ? rest.substring(p3 + 1, p4) : "";
  String artist   = (p5 != -1) ? rest.substring(p4 + 1, p5) : ((p4 != -1) ? rest.substring(p4 + 1) : "");
  String title    = (p5 != -1) ? rest.substring(p5 + 1) : "";

  // Извлекаем числа из id=X, pos=X, dur=X, vol=X
  String trackId = idPart.startsWith("id=") ? idPart.substring(3) : idPart;
  String posSec  = posPart.startsWith("pos=") ? posPart.substring(4) : "0";
  String durSec  = durPart.startsWith("dur=") ? durPart.substring(4) : "0";
  String volVal  = volPart.startsWith("vol=") ? volPart.substring(4) : "50";

  String json = "{";
  json += "\"status\":\"" + state + "\",";
  json += "\"track_id\":" + (trackId.length() > 0 ? trackId : "0") + ",";
  json += "\"position_sec\":" + (posSec.length() > 0 ? posSec : "0") + ",";
  json += "\"duration_sec\":" + (durSec.length() > 0 ? durSec : "0") + ",";
  json += "\"volume\":" + (volVal.length() > 0 ? volVal : "50") + ",";
  json += "\"artist\":\"" + escapeJsonString(artist) + "\",";
  json += "\"title\":\"" + escapeJsonString(title) + "\"";
  json += "}";

  Serial.print("[STM->MQTT] Публикуем статус: ");
  Serial.println(json);
  // Публикуем с флагом retain = true, чтобы новые клиенты сразу получали статус
  client.publish(topic_status, json.c_str(), true);
}

// Парсинг времени от STM32 (#TIME:sec)
void handleStmTime(const String& line) {
  String sec = line.substring(6);
  sec.trim();
  String json = "{\"pos_sec\":" + sec + "}";
  client.publish(topic_heartbeat, json.c_str(), false);
}

// Обработка завершенной строки, полученной от STM32
void processStmLine(const String& line) {
  if (line.startsWith("#STATUS:")) {
    handleStmStatus(line);
  } else if (line.startsWith("#TIME:")) {
    handleStmTime(line);
  } else if (line.startsWith("#LIST_START:")) {
    collectingTrackList = true;
    firstTrackInList = true;
    String countStr = line.substring(12);
    countStr.trim();
    trackListJson = "{\"count\":" + countStr + ",\"tracks\":[";
    Serial.println("[STM->ESP] Начало приема списка треков...");
  } else if (line.startsWith("#TRK:") && collectingTrackList) {
    // Формат: #TRK:<id>|<name>|<artist>|<title>|<dur>
    String rest = line.substring(5);
    int p1 = rest.indexOf('|');
    int p2 = (p1 != -1) ? rest.indexOf('|', p1 + 1) : -1;
    int p3 = (p2 != -1) ? rest.indexOf('|', p2 + 1) : -1;
    int p4 = (p3 != -1) ? rest.indexOf('|', p3 + 1) : -1;

    String trkId  = (p1 != -1) ? rest.substring(0, p1) : "0";
    String fname  = (p2 != -1) ? rest.substring(p1 + 1, p2) : "";
    String artist = (p3 != -1) ? rest.substring(p2 + 1, p3) : "";
    String title  = (p4 != -1) ? rest.substring(p3 + 1, p4) : "";
    String dur    = (p4 != -1) ? rest.substring(p4 + 1) : "0";
    dur.trim();

    if (!firstTrackInList) {
      trackListJson += ",";
    }
    trackListJson += "{";
    trackListJson += "\"id\":" + trkId + ",";
    trackListJson += "\"filename\":\"" + escapeJsonString(fname) + "\",";
    trackListJson += "\"artist\":\"" + escapeJsonString(artist) + "\",";
    trackListJson += "\"title\":\"" + escapeJsonString(title) + "\",";
    trackListJson += "\"duration\":" + (dur.length() > 0 ? dur : "0");
    trackListJson += "}";
    firstTrackInList = false;
  } else if (line.startsWith("#LIST_END") && collectingTrackList) {
    collectingTrackList = false;
    trackListJson += "]}";
    Serial.print("[STM->MQTT] Публикуем треклист в MQTT (длина: ");
    Serial.print(trackListJson.length());
    Serial.println(" байт, retain=true)...");
    bool pubOk = client.publish(topic_tracklist, trackListJson.c_str(), true);
    if (pubOk) {
      Serial.println("[STM->MQTT] Треклист успешно опубликован!");
    } else {
      Serial.println("[STM->MQTT] ОШИБКА: publish() вернул false! Проверьте размер буфера client.setBufferSize() или подключение.");
    }
  } else {
    // Обычные строки от STM32 дублируем в консоль ПК для отладки
    Serial.print("[STM32] ");
    Serial.println(line);
  }
}

// Подключение к Wi-Fi
void setupWiFi() {
  delay(10);
  Serial.println();
  Serial.print("[WiFi] Подключение к ");
  Serial.println(ssid);

  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  Serial.println();
  Serial.println("[WiFi] Успешно подключено!");
  Serial.print("[WiFi] IP-адрес: ");
  Serial.println(WiFi.localIP());
}

// Подключение к MQTT
boolean reconnect() {
  Serial.print("[MQTT] Попытка подключения к EMQX Cloud...");
  String clientId = "ESP32_AudioPlayer_" + String(random(0xffff), HEX);

  if (client.connect(clientId.c_str(), mqtt_username, mqtt_password)) {
    Serial.println(" УСПЕШНО!");
    // Подписываемся на команды
    client.subscribe(topic_cmd);
    Serial.print("[MQTT] Подписались на топик команд: ");
    Serial.println(topic_cmd);

    // Запрашиваем у STM32 актуальный список файлов и статус с паузой
    Serial2.println("get_list");
    delay(100);
    Serial2.println("get_status");
  } else {
    Serial.print(" ОШИБКА, код: ");
    Serial.println(client.state());
  }
  return client.connected();
}

void setup() {
  Serial.begin(115200);

  // Аппаратный UART2 для связи со STM32 на скорости 115200
  Serial2.begin(115200, SERIAL_8N1, STM32_RX_PIN, STM32_TX_PIN);

  setupWiFi();

  // Отключаем строгую проверку сертификата TLS
  espClient.setInsecure();

  // Увеличиваем буфер PubSubClient до 4096 байт для больших списков треков
  client.setBufferSize(4096);
  client.setServer(mqtt_broker, mqtt_port);
  client.setCallback(mqttCallback);
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    setupWiFi();
  }

  if (!client.connected()) {
    unsigned long now = millis();
    if (now - lastReconnectAttempt > 5000) {
      lastReconnectAttempt = now;
      if (reconnect()) {
        lastReconnectAttempt = 0;
      }
    }
  } else {
    client.loop();
  }

  // Читаем посимвольно из STM32 и собираем строки
  while (Serial2.available()) {
    char c = (char)Serial2.read();
    if (c == '\r') continue;
    if (c == '\n') {
      if (stmRxBuffer.length() > 0) {
        processStmLine(stmRxBuffer);
        stmRxBuffer = "";
      }
    } else {
      if (stmRxBuffer.length() < 512) {
        stmRxBuffer += c;
      }
    }
  }
}
