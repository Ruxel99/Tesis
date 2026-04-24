#  FireHub — Sistema de Detección de Incendios con IA y ESP32-S3

> Tesis de grado · Diseño de un Prototipo de Sistema de Alarma y
Aspersores contra Incendios para Reducir
Pérdidas Humanas y Materiales basado en IoT

---

##  Descripción

**FireHub** es un sistema inteligente de detección temprana de incendios que combina:

- **Visión por computadora** con un modelo YOLOv8 personalizado entrenado para detectar llamas y humo.
- **Microcontrolador ESP32-S3** con cámara integrada para inferencia en el borde (*edge inference*).
- **Sensores analógicos** MQ-2 (gas/humo) y KY-026 (llama) para detección multimodal.
- **Notebooks Jupyter** para el entrenamiento, evaluación y caracterización de sensores.

---

##  Estructura del repositorio

```
Tesis/
├── main/                          # Código fuente ESP32-S3 (ESP-IDF, C)
├── managed_components/            # Componentes gestionados por ESP-IDF
├── CMakeLists.txt                 # Configuración de compilación ESP-IDF
├── sdkconfig                      # Configuración del SDK (generada)
├── sdkconfig.defaults             # Configuración por defecto del proyecto
├── dependencies.lock              # Versiones bloqueadas de dependencias
│
├── detect.py                      # Script de detección YOLOv8 (Python)
├── firehub_train_v2_(2).ipynb     # Entrenamiento del modelo FireHub v2
├── firehub_eval.ipynb             # Evaluación y métricas del modelo
├── caracterizacion_mq2.ipynb      # Caracterización sensor de gas MQ-2
├── caracterizacion_llama_KY026.ipynb  # Caracterización sensor de llama KY-026
└── log_firehub.txt                # Log del entrenamiento
```

---

##  Tecnologías

| Componente | Tecnología |
|---|---|
| Modelo de detección | YOLOv8 (Ultralytics) |
| Microcontrolador | ESP32-S3 |
| Framework embebido | ESP-IDF |
| Lenguaje embebido | C |
| Entrenamiento / análisis | Python · Jupyter Notebook |
| Sensor de gas/humo | MQ-2 |
| Sensor de llama | KY-026 |

---

## Configuración y uso

### Requisitos previos

**Para el firmware (ESP32-S3):**
- [ESP-IDF v5.x](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/get-started/) instalado y configurado.
- Toolchain de ESP32-S3.

**Para el entrenamiento y detección (Python):**
- Python 3.9 o superior.
- Dependencias:

```bash
pip install ultralytics opencv-python numpy matplotlib jupyter
```

---

### 1. Firmware ESP32-S3

Clonar el repositorio y compilar con ESP-IDF:

```bash
git clone https://github.com/Ruxel99/Tesis.git
cd Tesis

# Configurar el target
idf.py set-target esp32s3

# Compilar
idf.py build

# Flashear al dispositivo
idf.py -p /dev/ttyUSB0 flash monitor
```

---

### 2. Entrenamiento del modelo YOLOv8

Abrir el notebook de entrenamiento en Jupyter:

```bash
jupyter notebook firehub_train_v2_(2).ipynb
```

El notebook cubre:
- Carga y preprocesamiento del dataset de fuego/humo.
- Configuración de hiperparámetros de YOLOv8.
- Entrenamiento y exportación del modelo.

---

### 3. Evaluación del modelo

```bash
jupyter notebook firehub_eval.ipynb
```

Incluye métricas de mAP, precisión, recall y análisis de la matriz de confusión.

---

### 4. Detección en tiempo real (PC)

```bash
python detect.py
```

---

### 5. Caracterización de sensores

| Notebook | Sensor | Descripción |
|---|---|---|
| `caracterizacion_mq2.ipynb` | MQ-2 | Curva Rs/Ro, umbrales de detección de gas/humo |
| `caracterizacion_llama_KY026.ipynb` | KY-026 | Sensibilidad a longitudes de onda de llama |



## Resultados del modelo

Los resultados del entrenamiento se encuentran registrados en `log_firehub.txt`. Las métricas detalladas se obtienen ejecutando `firehub_eval.ipynb`.

---

##  Licencia

Este repositorio es material de tesis académica. Uso permitido con atribución al autor.

---

##  Autores

**Axel Sebastian Alzate Figueroa 20172005121**
**Melissa Daza Leon 20172005074**
