/*
 * BioSync - Firmware ESP32 (versión combinada)
 *
 * Sistema IoT de monitoreo para compostaje doméstico aeróbico.
 * Integra lectura de sensores con promedio móvil, semáforo LED autónomo
 * (Verde = Óptimo, Amarillo = Medio óptimo, Rojo = Peligro),
 * botón físico de "Modo Carga" y sincronización HTTP/JSON con el backend.
 *
 *  - Cada 1 s lee los sensores y aplica un promedio móvil (reduce falsos positivos).
 *  - Cada 3 s envía la telemetría al servidor (HTTP POST, JSON).
 *  - El servidor dictamina el estado y el ESP32 enciende el semáforo con ese resultado.
 *    Si no hay Wi-Fi o el servidor no responde, evalúa localmente con las mismas reglas.
 *  - BOTÓN (D27): registra un ingreso de materia orgánica. Activa el MODO CARGA:
 *    umbrales más flexibles por un tiempo. Se refleja en la web y en la app, y al
 *    revés: si el modo carga se inicia o termina desde la web/app, el ESP32 lo sigue.
 *  - Los umbrales y la duración del modo carga se sincronizan desde el servidor.
 *
 * Librerías: WiFi y HTTPClient (incluidas en el core ESP32),
 *            OneWire y DallasTemperature (Gestor de Librerías).
 */

#include <WiFi.h>
#include <HTTPClient.h>
#include <OneWire.h>
#include <DallasTemperature.h>

const char* ssid = "TU_WIFI_2.4GHZ";
const char* password = "TU_PASSWORD_WIFI";

const char* SERVER_BASE = "http://TU_IP_SERVIDOR:3000";
const char* API_KEY = "TU_API_KEY";

const int pinTemp = 4;
const int pinHumedad = 34;
const int pinGas = 35;

const int ledRojo = 12;
const int ledAmarillo = 13;
const int ledVerde = 14;
const int pinBoton = 27;
const int pinBuzzer = -1;

const int HUM_RAW_SECO = 2350;
const int HUM_RAW_MOJADO = 1150;

unsigned long duracionModoCarga = 20000;

const unsigned long INTERVALO_MUESTREO_MS = 1000;
const unsigned long INTERVALO_ENVIO_MS = 3000;
const unsigned long INTERVALO_CONFIG_MS = 300000;
const unsigned long REINTENTO_WIFI_MS = 15000;
const unsigned long PERIODO_BUZZER_MS = 500;

const int N = 10;

enum Estado { OPTIMO, ADVERTENCIA, CRITICO };

struct Umbrales {
  float gasMax;
  float humMax;
  float humMin;
  float tempMax;
};

Umbrales umbralesBase = {70.0, 80.0, 30.0, 60.0};
float tolGas = 15.0;
float tolHum = 10.0;
float tolTemp = 5.0;

OneWire oneWire(pinTemp);
DallasTemperature sensorTemp(&oneWire);

float bufHumedad[N], bufGas[N];
int idx = 0, cuenta = 0;
float tempActual = 0;
bool tempValida = false;

Estado estadoActual = OPTIMO;
bool buzzerActivo = false;

bool modoCargaActivo = false;
unsigned long tiempoInicioCarga = 0;
bool ingresoEnServidor = false;
bool ultimoEnvioOk = false;

bool botonPrevio = HIGH;
unsigned long tBoton = 0;
bool feedbackActivo = false;
unsigned long feedbackHasta = 0;

String nodoId;
String nodoIdUrl;

unsigned long tMuestreo = 0, tEnvio = 0, tConfig = 0, tWifi = 0;

void aplicarEstado(Estado e) {
  digitalWrite(ledRojo, LOW);
  digitalWrite(ledAmarillo, LOW);
  digitalWrite(ledVerde, LOW);
  switch (e) {
    case OPTIMO:      digitalWrite(ledVerde, HIGH);    break;
    case ADVERTENCIA: digitalWrite(ledAmarillo, HIGH); break;
    case CRITICO:     digitalWrite(ledRojo, HIGH);     break;
  }
  buzzerActivo = (e == CRITICO);
  estadoActual = e;
}

void actualizarBuzzer() {
  if (pinBuzzer < 0) return;
  if (!buzzerActivo) { digitalWrite(pinBuzzer, LOW); return; }
  digitalWrite(pinBuzzer, ((millis() / PERIODO_BUZZER_MS) % 2 == 0) ? HIGH : LOW);
}

void iniciarFeedback() {
  feedbackActivo = true;
  feedbackHasta = millis() + 300;
  digitalWrite(ledRojo, LOW);
  digitalWrite(ledVerde, HIGH);
  digitalWrite(ledAmarillo, HIGH);
}

void actualizarFeedback(unsigned long ahora) {
  if (feedbackActivo && ahora >= feedbackHasta) {
    feedbackActivo = false;
    aplicarEstado(estadoActual);
  }
}

Umbrales umbralesVigentes() {
  Umbrales u = umbralesBase;
  if (modoCargaActivo) {
    u.gasMax = fminf(100.0, umbralesBase.gasMax + tolGas);
    u.humMax = fminf(100.0, umbralesBase.humMax + tolHum);
    u.humMin = fmaxf(0.0, umbralesBase.humMin - tolHum);
    u.tempMax = umbralesBase.tempMax + tolTemp;
  }
  return u;
}

Estado evaluarLocal(float t, float h, float g) {
  Umbrales u = umbralesVigentes();
  if (g > u.gasMax || h > u.humMax) return CRITICO;
  if (h < u.humMin || t > u.tempMax) return ADVERTENCIA;
  return OPTIMO;
}

void iniciarModoCarga(unsigned long ahora, bool registrado) {
  modoCargaActivo = true;
  tiempoInicioCarga = ahora;
  ingresoEnServidor = registrado;
}

void terminarModoCarga(const char* motivo) {
  modoCargaActivo = false;
  ingresoEnServidor = false;
  Serial.print("\n>>> [ESTABILIZACIÓN COMPLETADA] Volviendo a parámetros normales (");
  Serial.print(motivo);
  Serial.println(") <<<\n");
}

void actualizarModoCarga(unsigned long ahora) {
  if (!modoCargaActivo) return;
  if (ingresoEnServidor && ultimoEnvioOk) return;
  if (ahora - tiempoInicioCarga >= duracionModoCarga) {
    terminarModoCarga("tiempo local");
  }
}

int solicitar(const char* metodo, const String& ruta, const String& cuerpo, String &respuesta) {
  if (WiFi.status() != WL_CONNECTED) return -1;

  HTTPClient http;
  http.setTimeout(3000);
  String url = String(SERVER_BASE) + ruta;
  if (!http.begin(url)) return -1;
  http.addHeader("x-api-key", API_KEY);

  int codigo;
  if (strcmp(metodo, "POST") == 0) {
    http.addHeader("Content-Type", "application/json");
    codigo = http.POST(cuerpo);
  } else {
    codigo = http.GET();
  }
  if (codigo > 0) respuesta = http.getString();
  http.end();
  return codigo;
}

bool jsonNumero(const String &json, const char* clave, float &valor) {
  String patron = String("\"") + clave + "\":";
  int i = json.indexOf(patron);
  if (i < 0) return false;
  valor = json.substring(i + patron.length()).toFloat();
  return true;
}

bool jsonBooleano(const String &json, const char* clave, bool &valor) {
  String patron = String("\"") + clave + "\":";
  int i = json.indexOf(patron);
  if (i < 0) return false;
  valor = json.substring(i + patron.length()).startsWith("true");
  return true;
}

bool jsonTexto(const String &json, const char* clave, String &valor) {
  String patron = String("\"") + clave + "\":\"";
  int i = json.indexOf(patron);
  if (i < 0) return false;
  i += patron.length();
  int fin = json.indexOf('"', i);
  if (fin < 0) return false;
  valor = json.substring(i, fin);
  return true;
}

bool enviarTelemetria(float t, float h, float g, Estado &estadoServidor, bool &modoServidor) {
  char cuerpo[160];
  snprintf(cuerpo, sizeof(cuerpo),
           "{\"nodo_id\":\"%s\",\"temperatura\":%.2f,\"humedad\":%.2f,\"nivel_gas\":%.2f}",
           nodoId.c_str(), t, h, g);

  String r;
  int codigo = solicitar("POST", "/api/telemetria", cuerpo, r);
  if (codigo != 200 && codigo != 201) {
    if (codigo > 0) Serial.printf("Servidor respondió HTTP %d\n", codigo);
    return false;
  }

  String e;
  if (!jsonTexto(r, "estado", e)) return false;
  if      (e == "CRITICO")     estadoServidor = CRITICO;
  else if (e == "ADVERTENCIA") estadoServidor = ADVERTENCIA;
  else if (e == "OPTIMO")      estadoServidor = OPTIMO;
  else return false;

  jsonBooleano(r, "modo_ingreso", modoServidor);
  return true;
}

bool registrarIngresoServidor() {
  String r;
  int codigo = solicitar("POST", "/api/nodos/" + nodoIdUrl + "/ingresos",
                         "{\"material\":\"Ingreso desde boton fisico (ESP32)\"}", r);
  return codigo == 201 || codigo == 409;
}

void sincronizarConfiguracion() {
  String r;
  if (solicitar("GET", "/api/configuracion", "", r) != 200) return;

  float v;
  if (jsonNumero(r, "temp_max", v)) umbralesBase.tempMax = v;
  if (jsonNumero(r, "hum_min", v)) umbralesBase.humMin = v;
  if (jsonNumero(r, "hum_max", v)) umbralesBase.humMax = v;
  if (jsonNumero(r, "gas_max", v)) umbralesBase.gasMax = v;
  if (jsonNumero(r, "tol_temp", v)) tolTemp = v;
  if (jsonNumero(r, "tol_hum", v)) tolHum = v;
  if (jsonNumero(r, "tol_gas", v)) tolGas = v;
  if (jsonNumero(r, "ingreso_duracion_seg", v) && v >= 1) duracionModoCarga = (unsigned long)(v * 1000.0);

  Serial.printf("Umbrales sincronizados: gas>%.0f hum %.0f-%.0f temp>%.0f | modo carga %lu s\n",
                umbralesBase.gasMax, umbralesBase.humMin, umbralesBase.humMax,
                umbralesBase.tempMax, duracionModoCarga / 1000);
}

void sincronizarModoConServidor(bool modoServidor, unsigned long ahora) {
  if (modoServidor && !modoCargaActivo) {
    iniciarModoCarga(ahora, true);
    Serial.println("\n>>> [MODO CARGA] Iniciado desde la web o la app <<<\n");
  } else if (!modoServidor && modoCargaActivo && ingresoEnServidor) {
    terminarModoCarga("finalizado en el servidor");
  }
}

void gestionarWifi(unsigned long ahora) {
  if (WiFi.status() == WL_CONNECTED) return;
  if (ahora - tWifi >= REINTENTO_WIFI_MS) {
    tWifi = ahora;
    Serial.println("Wi-Fi caído. Reintentando...");
    WiFi.reconnect();
  }
}

void alPresionarBoton(unsigned long ahora) {
  iniciarModoCarga(ahora, false);
  Serial.println("\n>>> [BOTÓN PRESIONADO] Materia orgánica agregada <<<");
  Serial.println(">>> Estabilizando mezcla: parámetros flexibles activados <<<\n");

  iniciarFeedback();

  if (WiFi.status() == WL_CONNECTED) {
    ingresoEnServidor = registrarIngresoServidor();
    Serial.println(ingresoEnServidor ? "Ingreso registrado en el servidor."
                                     : "No se pudo registrar el ingreso (se reintentará).");
  }
}

void revisarBoton(unsigned long ahora) {
  bool lectura = digitalRead(pinBoton);
  if (lectura != botonPrevio && ahora - tBoton > 50) {
    tBoton = ahora;
    botonPrevio = lectura;
    if (lectura == LOW && !modoCargaActivo) alPresionarBoton(ahora);
  }
}

void muestrear() {
  float t = sensorTemp.getTempCByIndex(0);
  sensorTemp.requestTemperatures();
  if (t == DEVICE_DISCONNECTED_C) {
    tempValida = false;
  } else {
    tempActual = t;
    tempValida = true;
  }

  int valorHumedad = analogRead(pinHumedad);
  int valorGas = analogRead(pinGas);
  int porcentajeHumedad = map(valorHumedad, HUM_RAW_SECO, HUM_RAW_MOJADO, 0, 100);
  porcentajeHumedad = constrain(porcentajeHumedad, 0, 100);
  float porcentajeGas = map(valorGas, 0, 4095, 0, 100);

  bufHumedad[idx] = porcentajeHumedad;
  bufGas[idx] = porcentajeGas;
  idx = (idx + 1) % N;
  if (cuenta < N) cuenta++;
}

float promedio(const float* buf) {
  float suma = 0;
  for (int i = 0; i < cuenta; i++) suma += buf[i];
  return suma / cuenta;
}

void cicloEnvio(unsigned long ahora) {
  float h = promedio(bufHumedad);
  float g = promedio(bufGas);
  float t = tempValida ? tempActual : NAN;
  bool hayWifi = (WiFi.status() == WL_CONNECTED);

  if (modoCargaActivo && !ingresoEnServidor && hayWifi) {
    ingresoEnServidor = registrarIngresoServidor();
  }

  Estado nuevo;
  bool modoServidor = modoCargaActivo;
  bool delServidor = false;
  if (tempValida && hayWifi) {
    delServidor = enviarTelemetria(t, h, g, nuevo, modoServidor);
    ultimoEnvioOk = delServidor;
  } else if (!hayWifi) {
    ultimoEnvioOk = false;
  }

  if (delServidor) {
    sincronizarModoConServidor(modoServidor, ahora);
  } else {
    nuevo = evaluarLocal(t, h, g);
  }

  Serial.println("--- Métricas BioSync ---");
  if (modoCargaActivo) {
    unsigned long transcurrido = ahora - tiempoInicioCarga;
    unsigned long restan = (transcurrido < duracionModoCarga) ? (duracionModoCarga - transcurrido) / 1000 : 0;
    Serial.print("[MODO CARGA ACTIVO - Restan ");
    Serial.print(restan);
    Serial.println(" s]");
  }
  if (!tempValida) {
    Serial.println("Temperatura: Error de lectura (Revisar conexión DS18B20 y resistencia 4.7k)");
  } else {
    Serial.print("Temperatura: "); Serial.print(tempActual); Serial.println(" °C");
  }
  Serial.print("Humedad: "); Serial.print(h); Serial.println(" %");
  Serial.print("Nivel Gas Nocivo: "); Serial.print(g); Serial.println(" %");

  aplicarEstado(nuevo);
  switch (nuevo) {
    case CRITICO:
      Serial.println("PELIGRO (ROJO): Gases críticos o exceso de humedad.");
      break;
    case ADVERTENCIA:
      Serial.println("MEDIO ÓPTIMO (AMARILLO): Revisar niveles (Regar o Ventilar).");
      break;
    case OPTIMO:
      Serial.println("ÓPTIMO (VERDE): Compostaje aeróbico saludable.");
      break;
  }
  Serial.println(delServidor ? "(estado dictaminado por el servidor)"
                             : "(estado evaluado localmente: sin servidor)");
  Serial.println("------------------------\n");
}

void setup() {
  Serial.begin(115200);
  delay(1000);

  pinMode(ledRojo, OUTPUT);
  pinMode(ledAmarillo, OUTPUT);
  pinMode(ledVerde, OUTPUT);
  digitalWrite(ledRojo, LOW);
  digitalWrite(ledAmarillo, LOW);
  digitalWrite(ledVerde, LOW);

  if (pinBuzzer >= 0) {
    pinMode(pinBuzzer, OUTPUT);
    digitalWrite(pinBuzzer, LOW);
  }

  pinMode(pinBoton, INPUT_PULLUP);

  sensorTemp.begin();
  sensorTemp.setWaitForConversion(false);
  sensorTemp.requestTemperatures();
  analogReadResolution(12);

  Serial.println();
  Serial.print("Conectando a Wi-Fi: ");
  Serial.println(ssid);
  WiFi.mode(WIFI_STA);
  nodoId = WiFi.macAddress();
  nodoIdUrl = nodoId;
  nodoIdUrl.replace(":", "%3A");
  WiFi.begin(ssid, password);

  int intentos = 0;
  while (WiFi.status() != WL_CONNECTED && intentos < 20) {
    delay(500);
    Serial.print(".");
    intentos++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWi-Fi Conectado exitosamente.");
    Serial.print("Dirección IP: ");
    Serial.println(WiFi.localIP());
    sincronizarConfiguracion();
  } else {
    Serial.println("\nNo se pudo conectar al Wi-Fi. Iniciando BioSync en modo local...");
  }

  tConfig = millis();
  Serial.print("Nodo ID: ");
  Serial.println(nodoId);
  Serial.println("BioSync Iniciado.");
}

void loop() {
  unsigned long ahora = millis();

  revisarBoton(ahora);
  actualizarFeedback(ahora);
  actualizarModoCarga(ahora);

  if (ahora - tMuestreo >= INTERVALO_MUESTREO_MS) {
    tMuestreo = ahora;
    muestrear();
  }

  if (ahora - tEnvio >= INTERVALO_ENVIO_MS && cuenta > 0) {
    tEnvio = ahora;
    cicloEnvio(ahora);
  }

  if (ahora - tConfig >= INTERVALO_CONFIG_MS) {
    tConfig = ahora;
    sincronizarConfiguracion();
  }

  gestionarWifi(ahora);
  actualizarBuzzer();
}
