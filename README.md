# BioSync — Sistema IoT de Monitoreo para Compostaje Doméstico

**BioSync** es un kit *retrofit* basado en **ESP32** diseñado para transformar cualquier compostera doméstica tradicional (200 a 500 L) en un sistema inteligente. Monitorea en tiempo real temperatura, humedad del sustrato y gases nocivos para mantener un compostaje aeróbico saludable y prevenir malos olores o plagas.

## Características principales
- **Monitoreo continuo con filtrado:** Lectura de sensores cada 1 segundo con promedio móvil (reduce falsos positivos) y envío de telemetría vía **HTTP POST (JSON)** cada 3 segundos.
- **Semáforo LED autónomo:** Indicador visual local con evaluación de respaldo si se pierde la conexión Wi-Fi:
  - **Verde (Óptimo):** Parámetros en rango ideal.
  - **Amarillo (Medio óptimo):** Humedad baja (< 30%) o temperatura elevada (> 60 °C).
  - **Rojo (Peligro):** Exceso de humedad (> 80%) o gases nocivos altos (> 70%).
- **Modo Carga (botón físico y remoto):** Al presionar el botón (`D27`) tras ingresar materia orgánica fresca, amplía temporalmente los umbrales de tolerancia para evitar falsas alarmas. Se sincroniza bidireccionalmente con la plataforma web.
- **Configuración dinámica:** Descarga automática de umbrales y duración del modo carga desde el servidor.

## Hardware y Stack Tecnológico
- **Microcontrolador:** ESP32 (DOIT DevKit V1) — Wi-Fi 2.4 GHz.
- **Sensores:** DS18B20 (Temperatura), Sensor Capacitivo v1.2 (Humedad), MQ-135 (Gases nocivos).
- **Interfaz física:** Semáforo LED (pines `D12`, `D13`, `D14`) y pulsador con `INPUT_PULLUP` (`D27`).
- **Firmware:** C++ (Arduino IDE), librerías `WiFi`, `HTTPClient`, `OneWire`, `DallasTemperature`.
- **Integración:** Comunicación vía API REST (JSON) hacia backend y dashboard web.

## Configuración rápida
1. Instala las librerías `OneWire` y `DallasTemperature` en Arduino IDE.
2. Abre `firmware/biosyncesp32/biosyncesp32.ino` y completa tus credenciales Wi-Fi (2.4 GHz), la IP del servidor y tu `API_KEY`.
3. Calibra las constantes `HUM_RAW_SECO` y `HUM_RAW_MOJADO` según las lecturas de tu sensor capacitivo.
4. Sube el firmware a la placa **DOIT ESP32 DEVKIT V1** y abre el Monitor Serie a `115200` baudios.

## Integración y Contexto del Proyecto
Proyecto desarrollado en equipo para la asignatura *Proyecto en TICs I* (Ingeniería Civil en Informática y Telecomunicaciones, UDP).

- **Mi rol:** Diseño e integración de hardware (ESP32 y sensores), desarrollo completo del firmware en C++, lógica de filtrado/semáforo autónomo y comunicación de telemetría vía API REST (JSON).
- **Interfaz Web (Dashboard):** Desarrollada en un repositorio complementario disponible en [biosync-frontend](https://github.com/B3-njamin/biosync-frontend).
