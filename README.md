# Ticker BTC/USD para Heltec Wireless Paper V1.2

Reloj de precio de Bitcoin en la pantalla e-ink de 2.13" (250×122) de la **Heltec Wireless Paper V1.2** (ESP32-S3). Cada ciclo consulta el precio, redibuja y entra en deep sleep unos 2 minutos. La imagen se queda en el panel sin alimentación. Si la red o la API fallan, sigue en pantalla el último precio y a qué hora se obtuvo.

La cabecera dice **BTC/USD**, pero la fuente principal es el par **Binance BTCUSDT** (Tether, no dólares). La línea de estado lo indica. Si Binance no responde, se usa Coinbase (BTC-USD) y, si tampoco, CoinGecko (USD).

## Hardware

- Placa: Heltec Wireless Paper **V1.2**
- MCU: ESP32-S3, 8 MB de flash
- Pantalla: e-ink monocromo 2.13", área útil 250×122 px en horizontal
- Clase de la librería: `EInkDisplay_WirelessPaperV1_2` (heltec-eink-modules)
- Zona horaria fija: **UTC-3**, sin horario de verano

La orientación es la del sketch original (`setRotation(1)`): el lado largo abajo, cabecera negra con BTC/USD y la hora, precio grande, porcentaje con chevron y el pie «Don't trust, verify».

## Qué se ve en pantalla

- Precio en dólares enteros con separador de miles (`$45,266`, `$100,000`). El tamaño de letra baja de 4 a 3 (o a 2) para que un precio de 6 dígitos y el porcentaje quepan en los 250 px.
- Porcentaje de 24 h con chevron. En Binance es `priceChangePercent`. En Coinbase se calcula con el último trade contra la apertura de 24 h. En CoinGecko es `usd_24h_change`.
- Reloj y fecha en UTC-3, también cuando el precio no se pudo actualizar.
- Línea de estado:
  - `Binance BTCUSDT`, `Coinbase BTC-USD` o `CoinGecko USD` si el dato es de este ciclo
  - `(TLS)` si hubo que saltarse la verificación del certificado
  - `sin Wi-Fi`, `HTTP 503` o `sin respuesta` si falló
  - `dato de HH:MM` con la hora del último precio bueno (memoria RTC)

## Wi-Fi

En la carpeta del sketch:

```bash
cp btc_usd_ticker/secrets.example.h btc_usd_ticker/secrets.h
```

Editar `WIFI_SSID` y `WIFI_PASS` en `secrets.h`. Ese archivo está en `.gitignore`. Si no existe, el firmware compila con los valores de ejemplo y la pantalla muestra `sin Wi-Fi`.

## Arduino IDE

1. Archivo → Preferencias → «Gestor de URLs Adicionales de Tarjetas»:

   `https://github.com/Heltec-Aaron-Lee/WiFi_Kit_series/releases/latest/download/package_heltec_esp32_index.json`

2. Herramientas → Placa → Gestor de placas. Instalar **Heltec ESP32 Series Dev-boards**.
3. Elegir la placa **Heltec Wireless Paper** (buscar «paper»). El variant de esa placa define `WIRELESS_PAPER`, que la librería necesita para los pines y para `Platform::prepareToSleep()`.
4. Gestor de librerías:
   - **heltec-eink-modules** de Todd Herbert, versión **4.6.x** (probada: 4.6.0)
   - **ArduinoJson** de Benoit Blanchon, versión **7.x**
5. Abrir `btc_usd_ticker/btc_usd_ticker.ino`. La carpeta tiene que llamarse igual que el `.ino`.
6. Crear `secrets.h` como arriba. Elegir el puerto y pulsar Subir.

Si el puerto no aparece o la subida falla: mantener **PRG**, pulsar **RST** y soltar **PRG** para entrar en modo descarga.

## PlatformIO

Desde la raíz del repositorio:

```bash
pio run -e wireless-paper
pio run -e wireless-paper -t upload
pio device monitor -b 115200
```

`platformio.ini` fija `espressif32@9.0.0` y la placa `heltec_wifi_lora_32_V3` (ESP32-S3, 8 MB) con `-D WIRELESS_PAPER`. Es la configuración que documenta heltec-eink-modules: la plataforma no trae una placa «Wireless Paper», y el macro elige los pines de esta placa y el deep sleep del LoRa y del panel. Librerías: `heltec-eink-modules@~4.6.0` (resuelta 4.6.0) y `ArduinoJson@^7.2.0` (resuelta 7.4.3).

## Energía

Antes, el `loop` hacía `delay(120000)` con la radio encendida. Ahora, después de dibujar, el firmware llama a `Platform::prepareToSleep()` (apaga el panel y deja el SX1262 dormido; la librería apunta a unos 18 µA **con batería**) y `esp_deep_sleep_start()` con despertar por timer a los **120 s**. El ciclo sigue siendo unos 2 minutos entre refrescos: el tiempo despierto (Wi-Fi, NTP, HTTP y el refresco completo del e-ink) se suma igual que antes se sumaba al `delay`.

Por USB el LED naranja de la placa sigue encendido; los 18 µA no se ven ahí. El refresco completo del e-ink sigue gastando un pico corto de corriente. Lo que alarga la batería es tener la radio apagada entre medias.

El precio, el porcentaje y la hora del último acierto viven en memoria RTC (`RTC_DATA_ATTR`). Un corte de alimentación los borra; un deep sleep no. El reloj se reintenta por NTP en cada despertar (`pool.ntp.org` y `time.nist.gov`). Si el NTP falla, se estima la hora con el contador RTC a partir del último sincronismo.

## TLS

Las peticiones usan el almacén de `btc_usd_ticker/certs.h` (no `setInsecure()` de entrada):

| Ancla | Para qué | Tipo | Vence |
| --- | --- | --- | --- |
| Amazon Root CA 1 | `data-api.binance.vision` | RSA 2048 | 2038-01-17 |
| GTS Root R4 | Coinbase | ECDSA P-384 | 2036-06-22 |
| WE1 (Google Trust Services) | emisor directo de Coinbase, por si el root P-384 no entra en el build | ECDSA P-256 | 2029-02-20 |
| ISRG Root X1 | CoinGecko, cadena cruzada | RSA 4096 | 2035-06-04 |
| ISRG Root YE | CoinGecko, jerarquía Let's Encrypt YE | ECDSA P-384 | 2045-09-02 |

Son anclas, no el certificado de hoja (ese rota solo cada pocos meses). Si un host cambia de CA, o antes del vencimiento:

```bash
openssl s_client -showcerts -servername HOST -connect HOST:443 </dev/null
openssl x509 -in hoja.pem -noout -issuer -dates
```

Descargar la raíz nueva del sitio de la CA, reemplazar el PEM en `certs.h` y volver a flashear. No pegar el certificado de hoja.

Si el handshake verificado no conecta (CA rotada, reloj muy desviado), hay **un** reintento sin verificar. Si ese sale bien, la línea de estado lleva `(TLS)` para que se vea que el certificado no se comprobó.

## Fuentes de precio

1. **Binance** `GET /api/v3/ticker/24hr?symbol=BTCUSDT` en `data-api.binance.vision`. Precio y variación 24 h. Etiqueta: `Binance BTCUSDT`.
2. **Coinbase Exchange** `GET /products/BTC-USD/stats`. Precio = último trade; variación = `(last-open)/open`. Etiqueta: `Coinbase BTC-USD`.
3. **CoinGecko** `simple/price` de `bitcoin` en `usd` con `usd_24h_change`. Etiqueta: `CoinGecko USD`.

No hace falta API key. El JSON se parsea con ArduinoJson.

## Licencia

MIT. Ver [LICENSE](LICENSE).

## English

Bitcoin price on a Heltec Wireless Paper V1.2 (ESP32-S3, 250×122 e-ink). Every cycle the board fetches a price, redraws, and deep-sleeps for 2 minutes via `Platform::prepareToSleep()` and a timer wakeup. The e-ink image stays. The last price is kept in RTC memory and, on failure, the status line shows `sin Wi-Fi`, an HTTP code, or `dato de HH:MM`.

Primary source is **Binance BTCUSDT** (Tether, not USD), labeled on screen. Fallbacks: Coinbase Exchange BTC-USD, then CoinGecko USD. Timezone is UTC-3. TLS uses the CA bundle in `btc_usd_ticker/certs.h`, with one unverified retry marked `(TLS)`.

Copy `btc_usd_ticker/secrets.example.h` to `secrets.h` and fill in Wi-Fi. Arduino IDE: add the Heltec board URL below, install **Heltec ESP32 Series Dev-boards**, select **Heltec Wireless Paper**, install heltec-eink-modules 4.6.x and ArduinoJson 7.x, open `btc_usd_ticker/btc_usd_ticker.ino`. PlatformIO from this repo: `pio run -e wireless-paper` (board `heltec_wifi_lora_32_V3`, `-D WIRELESS_PAPER`).

Board manager URL:

`https://github.com/Heltec-Aaron-Lee/WiFi_Kit_series/releases/latest/download/package_heltec_esp32_index.json`
