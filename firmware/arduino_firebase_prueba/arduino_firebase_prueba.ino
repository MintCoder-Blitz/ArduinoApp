#include "Arduino_LED_Matrix.h"
#include <WiFiS3.h>
#include "arduino_secrets.h"
#include <ArduinoHttpClient.h>
#include <ArduinoJson.h>
#include <EEPROM.h>
#include <NTPClient.h>
#include <RTC.h>
#include <WiFiUdp.h>
#include <string.h>

ArduinoLEDMatrix matrix;

// Pines (HC-06 conectado solo a RX/TX -> Serial1)
const int PIN_SENSOR = A0;
const int PIN_BOMBA = 7;
const int RELE_ON = LOW;
const int RELE_OFF = HIGH;

// Calibración sensor humedad (en seco ~1020)
const int UMBRAL_SECO = 750;
const int SENSOR_SECO = 1020;
const int SENSOR_HUMEDO = 350;

// Tiempos e intervalos (ms)
const unsigned long TIEMPO_RIEGO = 3000UL;
const unsigned long ESPERA_ENTRE_RIEGOS = 1800000UL;        // 30 min
const unsigned long INTERVALO_REGISTRO_LOCAL = 1800000UL;   // 30 min
const unsigned long INTERVALO_WIFI = 15000UL;               // 15 s
const unsigned long INTERVALO_COMANDO_FIREBASE = 5000UL;    // 5 s
const unsigned long INTERVALO_HORARIOS_FIREBASE = 30000UL;  // 30 s
const unsigned long INTERVALO_ESTADO_FIREBASE = 60000UL;    // 60 s
const unsigned long INTERVALO_SUBIDA_HISTORIAL = 15000UL;   // 15 s
const unsigned long INTERVALO_NTP = 21600000UL;             // 6 h
const unsigned long INTERVALO_AUTH = 3000000UL;             // 50 min
const unsigned long INTERVALO_REINTENTO_AUTH = 60000UL;     // 1 min

// Configuración EEPROM
const uint32_t EEPROM_MAGIC = 0x52494547;
const uint32_t EEPROM_LOG_MAGIC = 0x4C4F4731;
const int EEPROM_ADDR_HORARIOS = 0;
const int EEPROM_ADDR_HISTORIAL = 512;
const uint8_t MAX_ALARMAS = 8;
const uint8_t MAX_REGISTROS = 24;

struct AlarmaGuardada {
  char id[24];
  uint8_t hora;
  uint8_t minuto;
  uint8_t habilitada;
  uint8_t dias;
  uint8_t duracionSegundos;
  uint32_t ultimaFechaEjecutada;
};

struct HorariosGuardados {
  uint32_t magic;
  uint8_t cantidad;
  AlarmaGuardada alarmas[MAX_ALARMAS];
};

struct RegistroHistorial {
  char fechaHora[22];
  uint8_t humedadPct;
  uint16_t humedadRaw;
  uint8_t seca;
  uint8_t seRego;
  char motivo[36];
};

struct HistorialGuardado {
  uint32_t magic;
  uint8_t indiceSiguiente;
  uint8_t totalGuardados;
  RegistroHistorial registros[MAX_REGISTROS];
};

WiFiUDP ntpUDP;
NTPClient ntpClient(ntpUDP, "pool.ntp.org", -10800, 60000); // UTC-3 Chile
HorariosGuardados horarios;
HistorialGuardado historial;

// Timers
unsigned long ultimoRiego = 0;
unsigned long ultimoRegistroLocal = 0;
unsigned long ultimoIntentoWiFi = 0;
unsigned long ultimaConsultaComandoFirebase = 0;
unsigned long ultimaConsultaHorariosFirebase = 0;
unsigned long ultimaPublicacionFirebase = 0;
unsigned long ultimaSubidaHistorial = 0;
unsigned long ultimaSincronizacionNtp = 0;
unsigned long ultimaAutenticacion = 0;
unsigned long ultimoIntentoAutenticacion = 0;
unsigned long ultimaActividadBluetooth = 0;
unsigned long ultimoByteBluetooth = 0;

// Estado global
String mensajeBluetooth = "";
String firebaseIdToken = "";
String ultimoCommandId = "";
String ultimoMotivo = "Sin accion";

int estadoMostrado = -1;
bool ultimoSeRego = false;
bool seRegoEnPeriodoRegistro = false;
bool relojValido = false;
bool modoBluetooth = false;

// Bitmaps Matriz LED 8x12
byte GOTA[8][12] = {
  {0,0,0,0,0,1,1,0,0,0,0,0},
  {0,0,0,0,0,1,1,0,0,0,0,0},
  {0,0,0,0,1,1,1,1,0,0,0,0},
  {0,0,0,1,1,1,1,1,1,0,0,0},
  {0,0,0,1,1,1,1,1,1,0,0,0},
  {0,0,0,1,1,1,1,1,1,0,0,0},
  {0,0,0,1,1,1,1,1,1,0,0,0},
  {0,0,0,0,1,1,1,1,0,0,0,0}
};

byte EQUIS[8][12] = {
  {0,0,1,0,0,0,0,0,0,1,0,0},
  {0,0,0,1,0,0,0,0,1,0,0,0},
  {0,0,0,0,1,0,0,1,0,0,0,0},
  {0,0,0,0,0,1,1,0,0,0,0,0},
  {0,0,0,0,0,1,1,0,0,0,0,0},
  {0,0,0,0,1,0,0,1,0,0,0,0},
  {0,0,0,1,0,0,0,0,1,0,0,0},
  {0,0,1,0,0,0,0,0,0,1,0,0}
};

byte REGANDO[8][12] = {
  {1,0,1,0,1,0,1,0,1,0,1,0},
  {0,1,0,1,0,1,0,1,0,1,0,1},
  {1,0,1,0,1,0,1,0,1,0,1,0},
  {0,1,0,1,0,1,0,1,0,1,0,1},
  {1,0,1,0,1,0,1,0,1,0,1,0},
  {0,1,0,1,0,1,0,1,0,1,0,1},
  {1,0,1,0,1,0,1,0,1,0,1,0},
  {0,1,0,1,0,1,0,1,0,1,0,1}
};

// Prototipos
void regar(int duracionSegundos = TIEMPO_RIEGO / 1000);
void publicarEstadoFirebase();
void publicarEstadoBluetooth();
void registrarEstadoPeriodico();
void enviarHistorialBluetooth();
void subirHistorialPendienteFirebase();

String firebaseDevicePath() {
  return String("/devices/") + FIREBASE_OWNER_UID;
}

void setup() {
  pinMode(PIN_BOMBA, OUTPUT);
  digitalWrite(PIN_BOMBA, RELE_OFF);

  Serial.begin(115200);
  Serial1.begin(9600); // HC-06 en RX (pin 0) y TX (pin 1)

  analogReadResolution(10);

  matrix.begin();
  RTC.begin();
  ntpClient.begin();

  cargarHorariosEEPROM();
  cargarHistorialEEPROM();

  registrarEstadoPeriodico();
  iniciarWiFi();
}

void loop() {
  // 1. Escuchar datos recibidos por RX/TX desde el módulo HC-06
  leerComandosBluetooth();

  // 2. Si NO está conectado por Bluetooth, buscar WiFi y sincronizar con Firebase
  if (!modoBluetooth) {
    if (WiFi.status() != WL_CONNECTED &&
        millis() - ultimoIntentoWiFi >= INTERVALO_WIFI) {
      iniciarWiFi();
    }
    procesarFirebase();
  }

  // 3. Riegos autónomos operativos en ambos modos
  procesarRiegosProgramados();
  riegoAutomatico();

  // 4. Registro periódico cada 30 minutos
  if (millis() - ultimoRegistroLocal >= INTERVALO_REGISTRO_LOCAL) {
    registrarEstadoPeriodico();
  }

  // 5. Actualizar matriz LED
  actualizarMatriz();
}

void iniciarWiFi() {
  if (modoBluetooth) return;

  ultimoIntentoWiFi = millis();
  Serial.println("Iniciando conexion WiFi...");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void activarModoBluetooth() {
  if (!modoBluetooth) {
    modoBluetooth = true;
    WiFi.disconnect();
    Serial.println("Conectado por Bluetooth - Busqueda WiFi detenida");
  }
}

bool estaSeca() {
  return analogRead(PIN_SENSOR) > UMBRAL_SECO;
}

int porcentajeHumedad() {
  int lectura = analogRead(PIN_SENSOR);
  int porcentaje = map(lectura, SENSOR_SECO, SENSOR_HUMEDO, 0, 100);
  return constrain(porcentaje, 0, 100);
}

// Construye el mismo JSON de estado usado tanto para Firebase como para Bluetooth
String construirJsonEstado() {
  RTCTime hora;
  bool horaDisponible = RTC.getTime(hora) && hora.getYear() >= 2024;

  JsonDocument document;
  document["humedad_porcentaje"] = porcentajeHumedad();
  document["humedad_raw"] = analogRead(PIN_SENSOR);
  document["umbral_seco"] = UMBRAL_SECO;
  document["necesita_riego"] = estaSeca();
  document["se_rego"] = ultimoSeRego;
  document["motivo"] = ultimoMotivo;
  document["reloj_sincronizado"] = horaDisponible;

  if (horaDisponible) {
    document["hora_local"] = hora.toString();
  }

  String payload;
  serializeJson(document, payload);
  return payload;
}

// --- BLUETOOTH (HC-06 vía Serial1 TX/RX) ---

void procesarMensajeBluetooth(String cmd) {
  cmd.trim();
  cmd.toUpperCase();

  if (cmd.length() == 0) return;

  ultimaActividadBluetooth = millis();

  if (cmd == "WIFI") {
    modoBluetooth = false;
    ultimoMotivo = "Modo WiFi activo";
    Serial.println("Modo WiFi/Firebase activado por usuario");
    iniciarWiFi();
    return;
  }

  // Al recibir cualquier comando por TX/RX, activa modo Bluetooth y detiene WiFi
  activarModoBluetooth();

  if (cmd == "SI") {
    ultimoMotivo = "Riego manual confirmado por Bluetooth";
    ultimoSeRego = true;
    seRegoEnPeriodoRegistro = true;

    Serial.println("Ejecutando riego por Bluetooth (SI)");
    regar();
    publicarEstadoBluetooth();
    ultimoSeRego = false;

  } else if (cmd == "NO") {
    ultimoMotivo = "Riego rechazado por Bluetooth";
    ultimoSeRego = false;

    Serial.println("Riego rechazado por Bluetooth (NO)");
    publicarEstadoBluetooth();

  } else if (cmd == "ESTADO" || cmd == "VALOR" || cmd == "BT" || cmd == "BLUETOOTH") {
    publicarEstadoBluetooth();

  } else if (cmd == "HISTORIAL" || cmd == "REGISTRO") {
    enviarHistorialBluetooth();

  } else {
    Serial.print("Mensaje BT recibido: ");
    Serial.println(cmd);
    publicarEstadoBluetooth();
  }
}

void leerComandosBluetooth() {
  while (Serial1.available()) {
    // En cuanto llega un dato por RX, detener WiFi inmediatamente
    activarModoBluetooth();

    char c = Serial1.read();
    ultimoByteBluetooth = millis();

    if (c == '\n' || c == '\r') {
      if (mensajeBluetooth.length() > 0) {
        procesarMensajeBluetooth(mensajeBluetooth);
        mensajeBluetooth = "";
      }
    } else {
      if (mensajeBluetooth.length() < 64) {
        mensajeBluetooth += c;
      } else {
        mensajeBluetooth = "";
      }
    }
  }

  // Si la app envía "SI" o "NO" sin salto de línea (\n), procesarlo tras 80 ms de pausa
  if (mensajeBluetooth.length() > 0 && (millis() - ultimoByteBluetooth >= 80UL)) {
    procesarMensajeBluetooth(mensajeBluetooth);
    mensajeBluetooth = "";
  }
}

void publicarEstadoBluetooth() {
  // Envía por TX (Serial1) exactamente el mismo JSON que se sube a Firebase
  String jsonEstado = construirJsonEstado();
  Serial1.println(jsonEstado);
}

// --- REGISTRO HISTÓRICO EN EEPROM Y BLUETOOTH (CADA 30 MIN) ---

void cargarHistorialEEPROM() {
  EEPROM.get(EEPROM_ADDR_HISTORIAL, historial);

  if (historial.magic != EEPROM_LOG_MAGIC ||
      historial.indiceSiguiente >= MAX_REGISTROS ||
      historial.totalGuardados > MAX_REGISTROS) {
    memset(&historial, 0, sizeof(historial));
    historial.magic = EEPROM_LOG_MAGIC;
    EEPROM.put(EEPROM_ADDR_HISTORIAL, historial);
  }
}

void registrarEstadoPeriodico() {
  ultimoRegistroLocal = millis();

  RegistroHistorial reg;
  memset(&reg, 0, sizeof(reg));

  RTCTime hora;
  if (RTC.getTime(hora) && hora.getYear() >= 2024) {
    String ts = hora.toString();
    strncpy(reg.fechaHora, ts.c_str(), sizeof(reg.fechaHora) - 1);
  } else {
    snprintf(reg.fechaHora, sizeof(reg.fechaHora), "UPTIME:%lum", millis() / 60000UL);
  }

  reg.humedadRaw = analogRead(PIN_SENSOR);
  reg.humedadPct = porcentajeHumedad();
  reg.seca = estaSeca() ? 1 : 0;
  reg.seRego = seRegoEnPeriodoRegistro ? 1 : 0;
  strncpy(reg.motivo, ultimoMotivo.c_str(), sizeof(reg.motivo) - 1);

  historial.registros[historial.indiceSiguiente] = reg;
  historial.indiceSiguiente = (historial.indiceSiguiente + 1) % MAX_REGISTROS;
  if (historial.totalGuardados < MAX_REGISTROS) {
    historial.totalGuardados++;
  }
  EEPROM.put(EEPROM_ADDR_HISTORIAL, historial);

  seRegoEnPeriodoRegistro = false;

  Serial.print("[REGISTRO 30m] ");
  Serial.print(reg.fechaHora);
  Serial.print(" | Humedad: ");
  Serial.print(reg.humedadPct);
  Serial.println("%");

  if (modoBluetooth) {
    publicarEstadoBluetooth();
  }
}

void enviarHistorialBluetooth() {
  JsonDocument doc;
  JsonArray lista = doc["registros"].to<JsonArray>();

  uint8_t inicio = (historial.totalGuardados < MAX_REGISTROS)
                     ? 0
                     : historial.indiceSiguiente;

  for (uint8_t i = 0; i < historial.totalGuardados; i++) {
    uint8_t idx = (inicio + i) % MAX_REGISTROS;
    const RegistroHistorial &reg = historial.registros[idx];

    JsonObject item = lista.add<JsonObject>();
    item["fecha_hora"] = reg.fechaHora;
    item["humedad_porcentaje"] = reg.humedadPct;
    item["humedad_raw"] = reg.humedadRaw;
    item["necesita_riego"] = (reg.seca == 1);
    item["se_rego"] = (reg.seRego == 1);
    item["motivo"] = reg.motivo;
  }

  String payload;
  serializeJson(doc, payload);
  Serial1.println(payload);
}

// --- EEPROM ALARMAS ---

void cargarHorariosEEPROM() {
  EEPROM.get(EEPROM_ADDR_HORARIOS, horarios);

  if (horarios.magic != EEPROM_MAGIC || horarios.cantidad > MAX_ALARMAS) {
    memset(&horarios, 0, sizeof(horarios));
    horarios.magic = EEPROM_MAGIC;
    EEPROM.put(EEPROM_ADDR_HORARIOS, horarios);
  }
}

void guardarHorariosEEPROM() {
  EEPROM.put(EEPROM_ADDR_HORARIOS, horarios);
}

// --- FIREBASE ---

bool firebaseRequest(
  const char *host,
  const String &method,
  const String &path,
  const String &payload,
  String &response
) {
  if (modoBluetooth) return false;

  WiFiSSLClient secureClient;
  HttpClient http(secureClient, host, 443);
  http.setHttpResponseTimeout(10000);

  if (method == "GET") {
    http.get(path);
  } else if (method == "POST") {
    http.post(path, "application/json", payload);
  } else if (method == "PUT") {
    http.put(path, "application/json", payload);
  } else {
    return false;
  }

  int statusCode = http.responseStatusCode();
  response = http.responseBody();
  http.stop();

  if (statusCode == 401 || statusCode == 403) {
    firebaseIdToken = "";
    ultimaAutenticacion = 0;
  }

  if (statusCode < 200 || statusCode >= 300) {
    Serial.print("HTTP ");
    Serial.println(statusCode);
    return false;
  }

  return true;
}

bool autenticarFirebase() {
  if (strlen(FIREBASE_API_KEY) == 0 ||
      strlen(FIREBASE_DATABASE_HOST) == 0 ||
      strlen(FIREBASE_DEVICE_EMAIL) == 0 ||
      strlen(FIREBASE_DEVICE_PASSWORD) == 0 ||
      strlen(FIREBASE_OWNER_UID) == 0) {
    Serial.println("Configura Firebase en arduino_secrets.h");
    return false;
  }

  JsonDocument request;
  request["email"] = FIREBASE_DEVICE_EMAIL;
  request["password"] = FIREBASE_DEVICE_PASSWORD;
  request["returnSecureToken"] = true;

  String payload;
  serializeJson(request, payload);

  String response;
  String path = String("/v1/accounts:signInWithPassword?key=") + FIREBASE_API_KEY;

  if (!firebaseRequest("identitytoolkit.googleapis.com", "POST", path, payload, response)) {
    firebaseIdToken = "";
    ultimaAutenticacion = 0;
    return false;
  }

  JsonDocument result;
  DeserializationError error = deserializeJson(result, response);

  if (error || !result["idToken"].is<const char *>()) {
    firebaseIdToken = "";
    ultimaAutenticacion = 0;
    return false;
  }

  firebaseIdToken = result["idToken"].as<String>();
  ultimaAutenticacion = millis();
  Serial.println("Dispositivo autenticado con Firebase");
  return true;
}

void sincronizarReloj() {
  if (WiFi.status() != WL_CONNECTED || modoBluetooth) return;

  if (!ntpClient.update() && !ntpClient.forceUpdate()) {
    Serial.println("No se pudo sincronizar el reloj por NTP");
    return;
  }

  unsigned long epoch = ntpClient.getEpochTime();
  if (epoch < 1704067200UL) {
    Serial.println("Epoch NTP invalido");
    return;
  }

  RTCTime horaLocal(epoch);
  if (RTC.setTime(horaLocal)) {
    relojValido = true;
    ultimaSincronizacionNtp = millis();
    Serial.print("Reloj sincronizado: ");
    Serial.println(horaLocal.toString());
  }
}

bool sincronizarHorariosFirebase() {
  String response;
  String path = firebaseDevicePath() + "/alarms.json?auth=" + firebaseIdToken;

  if (!firebaseRequest(FIREBASE_DATABASE_HOST, "GET", path, "", response)) {
    return false;
  }

  HorariosGuardados nuevos = {};
  nuevos.magic = EEPROM_MAGIC;

  if (response != "null") {
    JsonDocument document;
    DeserializationError error = deserializeJson(document, response);

    if (error || !document.is<JsonObject>()) {
      return false;
    }

    for (JsonPair pair : document.as<JsonObject>()) {
      if (nuevos.cantidad >= MAX_ALARMAS) break;

      JsonObject alarm = pair.value().as<JsonObject>();
      int hora = alarm["hour"] | -1;
      int minuto = alarm["minute"] | -1;
      int dias = alarm["daysMask"] | 127;
      int duracion = alarm["durationSeconds"] | 3;

      if (hora < 0 || hora > 23 || minuto < 0 || minuto > 59 ||
          dias < 1 || dias > 127 || duracion < 1 || duracion > 30) {
        continue;
      }

      AlarmaGuardada &destino = nuevos.alarmas[nuevos.cantidad];
      const char *id = pair.key().c_str();
      strncpy(destino.id, id, sizeof(destino.id) - 1);
      destino.id[sizeof(destino.id) - 1] = '\0';

      destino.hora = hora;
      destino.minuto = minuto;
      destino.habilitada = alarm["enabled"] | false;
      destino.dias = dias;
      destino.duracionSegundos = duracion;

      for (uint8_t i = 0; i < horarios.cantidad; i++) {
        const AlarmaGuardada &anterior = horarios.alarmas[i];
        if (strcmp(anterior.id, destino.id) == 0 &&
            anterior.hora == destino.hora &&
            anterior.minuto == destino.minuto &&
            anterior.habilitada == destino.habilitada &&
            anterior.dias == destino.dias &&
            anterior.duracionSegundos == destino.duracionSegundos) {
          destino.ultimaFechaEjecutada = anterior.ultimaFechaEjecutada;
          break;
        }
      }

      nuevos.cantidad++;
    }
  }

  if (memcmp(&nuevos, &horarios, sizeof(horarios)) != 0) {
    horarios = nuevos;
    guardarHorariosEEPROM();
    Serial.print("Horarios actualizados: ");
    Serial.println(horarios.cantidad);
  }

  return true;
}

bool marcarComandoProcesado(const String &commandId) {
  String response;
  String path = firebaseDevicePath() + "/command/pending.json?auth=" + firebaseIdToken;

  if (!firebaseRequest(FIREBASE_DATABASE_HOST, "PUT", path, "false", response)) {
    return false;
  }

  ultimoCommandId = commandId;
  return true;
}

void procesarComandoFirebase() {
  if (modoBluetooth || firebaseIdToken.length() == 0 || WiFi.status() != WL_CONNECTED) {
    return;
  }

  String response;
  String path = firebaseDevicePath() + "/command.json?auth=" + firebaseIdToken;

  if (!firebaseRequest(FIREBASE_DATABASE_HOST, "GET", path, "", response)) {
    return;
  }

  if (response == "null" || response.length() == 0) return;

  JsonDocument document;
  DeserializationError error = deserializeJson(document, response);
  if (error || !document.is<JsonObject>()) return;

  bool pending = document["pending"] | false;
  String action = document["action"] | "";
  String commandId = document["commandId"] | "";

  action.trim();
  action.toUpperCase();
  commandId.trim();

  if (!pending || action.length() == 0 || commandId.length() == 0) return;

  if (commandId == ultimoCommandId) {
    marcarComandoProcesado(commandId);
    return;
  }

  ultimoCommandId = commandId;

  if (action == "SI") {
    ultimoMotivo = "Riego manual por Firebase";
    ultimoSeRego = true;
    seRegoEnPeriodoRegistro = true;
    regar();
    publicarEstadoFirebase();

  } else if (action == "NO") {
    ultimoMotivo = "Riego rechazado por Firebase";
    ultimoSeRego = false;
    publicarEstadoFirebase();
  }

  marcarComandoProcesado(commandId);
}

void publicarEstadoFirebase() {
  if (modoBluetooth || firebaseIdToken.length() == 0 || WiFi.status() != WL_CONNECTED) {
    return;
  }

  String payload = construirJsonEstado();
  String response;
  String path = firebaseDevicePath() + "/status.json?auth=" + firebaseIdToken;

  if (firebaseRequest(FIREBASE_DATABASE_HOST, "PUT", path, payload, response)) {
    ultimaPublicacionFirebase = millis();
    ultimoSeRego = false;
  }
}

void subirHistorialPendienteFirebase() {
  if (modoBluetooth ||
      firebaseIdToken.length() == 0 ||
      WiFi.status() != WL_CONNECTED ||
      historial.totalGuardados == 0) {
    return;
  }

  Serial.print("Subiendo ");
  Serial.print(historial.totalGuardados);
  Serial.println(" registros pendientes a Firebase...");

  uint8_t inicio = (historial.totalGuardados < MAX_REGISTROS)
                     ? 0
                     : historial.indiceSiguiente;

  JsonDocument doc;
  JsonArray lista = doc["registros"].to<JsonArray>();

  for (uint8_t i = 0; i < historial.totalGuardados; i++) {
    uint8_t idx = (inicio + i) % MAX_REGISTROS;
    const RegistroHistorial &reg = historial.registros[idx];

    JsonObject item = lista.add<JsonObject>();
    item["fecha_hora"] = reg.fechaHora;
    item["humedad_porcentaje"] = reg.humedadPct;
    item["humedad_raw"] = reg.humedadRaw;
    item["necesita_riego"] = (reg.seca == 1);
    item["se_rego"] = (reg.seRego == 1);
    item["motivo"] = reg.motivo;
  }

  String payload;
  serializeJson(doc, payload);

  String response;
  String path = firebaseDevicePath() + "/history.json?auth=" + firebaseIdToken;

  if (firebaseRequest(FIREBASE_DATABASE_HOST, "POST", path, payload, response)) {
    memset(&historial, 0, sizeof(historial));
    historial.magic = EEPROM_LOG_MAGIC;
    EEPROM.put(EEPROM_ADDR_HISTORIAL, historial);

    Serial.println("Historial subido a Firebase y borrado de la placa.");
  } else {
    Serial.println("Error al subir historial. Se conserva en placa para reintentar.");
  }
}

void procesarFirebase() {
  if (modoBluetooth || WiFi.status() != WL_CONNECTED) return;

  bool tokenVacio = firebaseIdToken.length() == 0;
  bool debeAutenticar = tokenVacio
    ? (ultimoIntentoAutenticacion == 0 || millis() - ultimoIntentoAutenticacion >= INTERVALO_REINTENTO_AUTH)
    : (millis() - ultimaAutenticacion >= INTERVALO_AUTH);

  if (debeAutenticar) {
    ultimoIntentoAutenticacion = millis();
    if (!autenticarFirebase()) return;
  }

  if (!relojValido || millis() - ultimaSincronizacionNtp >= INTERVALO_NTP) {
    sincronizarReloj();
  }

  if (millis() - ultimaConsultaComandoFirebase >= INTERVALO_COMANDO_FIREBASE) {
    ultimaConsultaComandoFirebase = millis();
    procesarComandoFirebase();
  }

  if (millis() - ultimaConsultaHorariosFirebase >= INTERVALO_HORARIOS_FIREBASE) {
    ultimaConsultaHorariosFirebase = millis();
    sincronizarHorariosFirebase();
  }

  if (millis() - ultimaPublicacionFirebase >= INTERVALO_ESTADO_FIREBASE) {
    publicarEstadoFirebase();
  }

  if (historial.totalGuardados > 0 &&
      millis() - ultimaSubidaHistorial >= INTERVALO_SUBIDA_HISTORIAL) {
    ultimaSubidaHistorial = millis();
    subirHistorialPendienteFirebase();
  }
}

// --- RIEGOS PROGRAMADOS Y AUTOMÁTICOS ---

uint32_t fechaActual(const RTCTime &hora) {
  return hora.getYear() * 10000UL +
         (static_cast<int>(hora.getMonth()) + 1) * 100UL +
         hora.getDayOfMonth();
}

void procesarRiegosProgramados() {
  RTCTime hora;
  if (!RTC.getTime(hora) || hora.getYear() < 2024) {
    relojValido = false;
    return;
  }

  relojValido = true;
  int diaSemana = static_cast<int>(hora.getDayOfWeek());
  uint8_t mascaraDia = 1U << diaSemana;
  uint32_t fecha = fechaActual(hora);
  int duracion = 0;

  for (uint8_t i = 0; i < horarios.cantidad; i++) {
    AlarmaGuardada &alarma = horarios.alarmas[i];

    if (alarma.habilitada &&
        (alarma.dias & mascaraDia) != 0 &&
        alarma.hora == hora.getHour() &&
        alarma.minuto == hora.getMinutes() &&
        alarma.ultimaFechaEjecutada != fecha) {
      alarma.ultimaFechaEjecutada = fecha;
      duracion = max(duracion, static_cast<int>(alarma.duracionSegundos));
    }
  }

  if (duracion > 0) {
    guardarHorariosEEPROM();
    ultimoMotivo = "Horario programado";
    ultimoSeRego = true;
    seRegoEnPeriodoRegistro = true;
    regar(duracion);

    if (modoBluetooth) {
      publicarEstadoBluetooth();
      ultimoSeRego = false;
    } else {
      publicarEstadoFirebase();
    }
  }
}

bool puedeRegarAutomaticamente() {
  return ultimoRiego == 0 || (millis() - ultimoRiego >= ESPERA_ENTRE_RIEGOS);
}

void riegoAutomatico() {
  if (estaSeca() && puedeRegarAutomaticamente()) {
    ultimoMotivo = "Riego automatico";
    ultimoSeRego = true;
    seRegoEnPeriodoRegistro = true;
    regar();

    if (modoBluetooth) {
      publicarEstadoBluetooth();
      ultimoSeRego = false;
    } else {
      publicarEstadoFirebase();
    }
  }
}

// --- MATRIZ LED Y BOMBA ---

void actualizarMatriz() {
  int nuevoEstado = 0;

  if (digitalRead(PIN_BOMBA) == RELE_ON) {
    nuevoEstado = 2; // Regando -> Trama alterna
  } else if (estaSeca()) {
    nuevoEstado = 1; // Suelo seco -> Equis
  } else {
    nuevoEstado = 0; // Suelo húmedo -> Gota
  }

  if (nuevoEstado != estadoMostrado) {
    estadoMostrado = nuevoEstado;

    if (estadoMostrado == 2) {
      matrix.renderBitmap(REGANDO, 8, 12);
    } else if (estadoMostrado == 1) {
      matrix.renderBitmap(EQUIS, 8, 12);
    } else {
      matrix.renderBitmap(GOTA, 8, 12);
    }
  }
}

void regar(int duracionSegundos) {
  if (duracionSegundos < 1) {
    duracionSegundos = TIEMPO_RIEGO / 1000;
  }

  ultimoRiego = millis();
  estadoMostrado = 2;
  matrix.renderBitmap(REGANDO, 8, 12);

  digitalWrite(PIN_BOMBA, RELE_ON);
  delay(static_cast<unsigned long>(duracionSegundos) * 1000UL);
  digitalWrite(PIN_BOMBA, RELE_OFF);

  actualizarMatriz();
}
