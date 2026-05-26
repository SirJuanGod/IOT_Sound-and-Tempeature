#!/usr/bin/env python3
import os
import json
import time
import logging
import signal
import sys
from datetime import datetime, timezone
from typing import Dict, Any, Optional
from dataclasses import dataclass
from pathlib import Path

import paho.mqtt.client as mqtt
from influxdb_client import InfluxDBClient, Point
from influxdb_client.client.write_api import SYNCHRONOUS
from dotenv import load_dotenv


# Configurar encoding para Windows
if sys.platform == "win32":
    import io
    sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
    sys.stderr = io.TextIOWrapper(sys.stderr.buffer, encoding='utf-8', errors='replace')


def find_env_file() -> str:
    """Busca el archivo .env en múltiples ubicaciones posibles."""
    script_dir = Path(__file__).parent.absolute()
    
    possible_paths = [
        script_dir / '.env',
        script_dir.parent / '.env',
        Path.cwd() / '.env',
        Path.home() / 'Desktop' / 'IOT' / 'IOT_Sound-and-Tempeature' / 'Software' / 'Local' / '.env',
    ]
    
    for path in possible_paths:
        if path.exists() and path.is_file():
            print(f"[OK] Archivo .env encontrado en: {path}")
            return str(path)
    
    return None


@dataclass
class BridgeStats:
    """Estadísticas del bridge"""
    messages_received: int = 0
    points_written: int = 0
    errors: int = 0
    start_time: datetime = None
    last_message_time: datetime = None
    discovered_topics: set = None

    def __post_init__(self):
        if self.start_time is None:
            self.start_time = datetime.now()
        if self.discovered_topics is None:
            self.discovered_topics = set()


class IoTBridge:

    def __init__(self, config_file: str = None):
        # Buscar el archivo .env
        if config_file is None:
            config_file = find_env_file()
        
        if config_file is None:
            raise FileNotFoundError("No se pudo encontrar el archivo .env")
        
        # Cargar variables de entorno
        load_dotenv(config_file)
        self.stats = BridgeStats()

        # Configurar logging
        self._setup_logging()

        # Inicializar clientes
        self._init_influxdb_client()
        self._init_mqtt_client()

        # Configurar topics MQTT - Suscribirse a todo para descubrir
        self._setup_mqtt_topics()

        # Variables de control
        self.running = True

        logging.info("IoT Bridge inicializado exitosamente")
        self._print_config_summary()

    def _print_config_summary(self):
        """Imprimir resumen de configuración"""
        logging.info("=" * 50)
        logging.info("RESUMEN DE CONFIGURACION")
        logging.info(f"InfluxDB URL: {self.influx_url}")
        logging.info(f"InfluxDB Bucket: {self.influx_bucket}")
        logging.info(f"InfluxDB Org: {self.influx_org}")
        logging.info(f"MQTT Broker: {self.mqtt_broker}:{self.mqtt_port}")
        logging.info("=" * 50)

    def _setup_logging(self):
        """Configurar sistema de logging"""
        log_dir = Path(__file__).parent / 'logs'
        log_dir.mkdir(exist_ok=True)
        
        log_file = log_dir / f'iot_bridge_{datetime.now().strftime("%Y%m%d")}.log'
        
        log_format = '%(asctime)s - %(name)s - %(levelname)s - %(message)s'

        handlers = [
            logging.StreamHandler(sys.stdout),
            logging.FileHandler(log_file, mode='a', encoding='utf-8')
        ]

        logging.basicConfig(
            level=logging.INFO,
            format=log_format,
            handlers=handlers
        )

        logging.getLogger('paho.mqtt.client').setLevel(logging.WARNING)
        logging.getLogger('influxdb_client').setLevel(logging.WARNING)
        
        logging.info(f"Logging configurado - Archivo: {log_file}")

    def _init_influxdb_client(self):
        """Inicializar cliente InfluxDB"""
        try:
            self.influx_url = os.getenv('INFLUXDB_URL')
            self.influx_token = os.getenv('INFLUXDB_TOKEN')
            self.influx_org = os.getenv('INFLUXDB_ORG')
            self.influx_bucket = os.getenv('INFLUXDB_BUCKET')

            missing_vars = []
            if not self.influx_url:
                missing_vars.append('INFLUXDB_URL')
            if not self.influx_token:
                missing_vars.append('INFLUXDB_TOKEN')
            if not self.influx_org:
                missing_vars.append('INFLUXDB_ORG')
            if not self.influx_bucket:
                missing_vars.append('INFLUXDB_BUCKET')
            
            if missing_vars:
                raise ValueError(f"Faltan variables en .env: {', '.join(missing_vars)}")

            self.influx_client = InfluxDBClient(
                url=self.influx_url,
                token=self.influx_token,
                org=self.influx_org,
                timeout=30000
            )

            self.write_api = self.influx_client.write_api(write_options=SYNCHRONOUS)
            self._test_influxdb_connection()

            logging.info(f"[OK] Cliente InfluxDB inicializado - Bucket: {self.influx_bucket}")

        except Exception as e:
            logging.error(f"[ERROR] Error inicializando InfluxDB: {e}")
            sys.exit(1)

    def _test_influxdb_connection(self):
        """Probar conexión a InfluxDB"""
        try:
            test_point = (
                Point("bridge_status")
                .tag("source", "iot_bridge")
                .tag("test_id", str(int(time.time())))
                .field("connection_status", 1)
                .field("message", "connected")
                .time(datetime.now(timezone.utc))
            )
            self.write_api.write(bucket=self.influx_bucket, record=test_point)
            logging.info("[OK] Conexion InfluxDB verificada")

        except Exception as e:
            logging.warning(f"[WARN] Test connection fallo: {e}")
            logging.info("[INFO] Continuando de todas formas...")

    def _init_mqtt_client(self):
        """Inicializar cliente MQTT"""
        try:
            self.mqtt_broker = os.getenv('MQTT_BROKER', 'broker.hivemq.com')
            self.mqtt_port = int(os.getenv('MQTT_PORT', 1883))
            self.mqtt_client_id = os.getenv('MQTT_CLIENT_ID', 'iot_bridge')
            
            # Client ID único
            self.mqtt_client_id = f"{self.mqtt_client_id}_{int(time.time())}"

            # Compatibilidad con nueva versión de paho-mqtt
            try:
                self.mqtt_client = mqtt.Client(
                    client_id=self.mqtt_client_id,
                    callback_api_version=mqtt.CallbackAPIVersion.VERSION2
                )
            except (AttributeError, TypeError):
                self.mqtt_client = mqtt.Client(self.mqtt_client_id)
            
            self.mqtt_client.on_connect = self._on_mqtt_connect
            self.mqtt_client.on_message = self._on_mqtt_message
            self.mqtt_client.on_disconnect = self._on_mqtt_disconnect

            logging.info(f"[OK] Cliente MQTT configurado - Broker: {self.mqtt_broker}:{self.mqtt_port}")

        except Exception as e:
            logging.error(f"[ERROR] Error configurando MQTT: {e}")
            sys.exit(1)

    def _setup_mqtt_topics(self):
        """Configurar topics MQTT a suscribir - Suscribirse a TODO para descubrir"""
        # Suscribirse a todo el árbol usc/iot/ para descubrir todos los topics
        self.topics = [
            "usc/iot/#",  # Captura ABSOLUTAMENTE todo bajo usc/iot/
        ]
        
        logging.info("=" * 50)
        logging.info("MODO DESCUBRIMIENTO - Suscrito a TODOS los topics usc/iot/#")
        logging.info("Se mostrarán todos los mensajes recibidos para identificar topics")
        logging.info("=" * 50)
        
        for topic in self.topics:
            logging.info(f"  - {topic}")

    def _on_mqtt_connect(self, client, userdata, flags, rc, properties=None):
        """Callback de conexión MQTT"""
        if rc == 0:
            logging.info("[OK] Conectado a MQTT broker")
            for topic in self.topics:
                result = client.subscribe(topic, qos=1)
                if result[0] == mqtt.MQTT_ERR_SUCCESS:
                    logging.info(f"[SUB] Suscrito a: {topic}")
                else:
                    logging.error(f"[ERROR] Error suscribiendo a {topic}")
        else:
            error_messages = {
                1: "Protocolo incorrecto",
                2: "Client ID invalido",
                3: "Servidor no disponible",
                4: "Usuario/contraseña incorrectos",
                5: "No autorizado",
            }
            logging.error(f"[ERROR] MQTT: {error_messages.get(rc, f'Error {rc}')}")

    def _on_mqtt_disconnect(self, client, userdata, rc, properties=None):
        """Callback de desconexión MQTT"""
        if rc != 0:
            logging.warning(f"[WARN] Desconexion inesperada (codigo: {rc})")
            self._reconnect_mqtt()
        else:
            logging.info("[OK] Desconectado de MQTT")

    def _reconnect_mqtt(self):
        """Reconectar a MQTT broker"""
        try:
            logging.info("[INFO] Intentando reconectar a MQTT...")
            time.sleep(5)
            self.mqtt_client.connect(self.mqtt_broker, self.mqtt_port, 60)
        except Exception as e:
            logging.error(f"[ERROR] Error reconectando: {e}")

    def _on_mqtt_message(self, client, userdata, msg):
        """Procesar mensajes MQTT recibidos - Con descubrimiento de topics"""
        try:
            self.stats.messages_received += 1
            self.stats.last_message_time = datetime.now()

            topic = msg.topic
            payload = msg.payload.decode().strip()
            
            # Registrar topic descubierto
            if topic not in self.stats.discovered_topics:
                self.stats.discovered_topics.add(topic)
                logging.info(f"[NUEVO TOPIC] {topic}")
                logging.info(f"  Payload de ejemplo: {payload[:100]}")
                logging.info(f"  Total topics descubiertos: {len(self.stats.discovered_topics)}")
            
            # Log detallado del mensaje
            logging.info(f"[MSG] Topic: {topic}")
            logging.info(f"[MSG] Payload: {payload[:200]}{'...' if len(payload) > 200 else ''}")
            
            # Intentar extraer información del topic
            topic_parts = topic.split('/')
            logging.info(f"[PARSE] Partes del topic: {topic_parts}")
            
            # Análisis automático del tipo de dato
            self._auto_detect_and_process(topic, payload)
                    
        except Exception as e:
            self.stats.errors += 1
            logging.error(f"[ERROR] Procesando mensaje: {e}")

    def _auto_detect_and_process(self, topic: str, payload: str):
        """Detectar automáticamente el tipo de dato y procesarlo"""
        topic_lower = topic.lower()
        payload_lower = payload.lower()
        
        # Obtener configuración
        location = os.getenv('LOCATION', 'Laboratorio_USC')
        lab_session = os.getenv('LAB_SESSION', 'Grupo02')
        
        # Extraer device_id y group_id del topic
        topic_parts = topic.split('/')
        device_id = "unknown"
        group_id = "unknown"
        
        # Intentar encontrar device_id en el topic
        for i, part in enumerate(topic_parts):
            if 'esp32' in part.lower() or 'device' in part.lower():
                if i + 1 < len(topic_parts):
                    device_id = topic_parts[i + 1]
                else:
                    device_id = part
                break
            elif i > 0 and len(part) > 3:
                device_id = part
        
        # Buscar group_id
        if len(topic_parts) > 3:
            group_id = topic_parts[3] if len(topic_parts) > 3 else "unknown"
        
        # Detectar por palabras clave en el topic
        if 'temp' in topic_lower:
            self._process_temperature(payload, device_id, group_id, location, lab_session)
            
        elif 'humidity' in topic_lower or 'hum' in topic_lower:
            self._process_humidity(payload, device_id, group_id, location, lab_session)
            
        elif 'db' in topic_lower or 'sound' in topic_lower or 'decibel' in topic_lower:
            self._process_sound_level(payload, device_id, group_id, location, lab_session)
            
        elif 'mpu' in topic_lower or 'accel' in topic_lower or 'gyro' in topic_lower:
            self._process_mpu_data(payload, device_id, group_id, location, lab_session)
            
        else:
            # Detectar por el contenido del payload
            try:
                # Intentar convertir a número
                value = float(payload)
                
                # Clasificar por el rango del valor
                if -40 <= value <= 85:
                    logging.info(f"[AUTO] Detectado como temperatura: {value}C")
                    self._process_temperature(payload, device_id, group_id, location, lab_session)
                elif 0 <= value <= 100:
                    logging.info(f"[AUTO] Detectado como humedad: {value}%")
                    self._process_humidity(payload, device_id, group_id, location, lab_session)
                elif 0 <= value <= 120:
                    logging.info(f"[AUTO] Detectado como nivel de sonido: {value}dB")
                    self._process_sound_level(payload, device_id, group_id, location, lab_session)
                else:
                    logging.warning(f"[AUTO] Valor no clasificado: {value} del topic {topic}")
                    
            except ValueError:
                # No es un número, podría ser JSON
                if payload.startswith('{'):
                    logging.info(f"[AUTO] Detectado como JSON")
                    self._process_json_data(payload, device_id, group_id, "unknown", location, lab_session)
                else:
                    logging.warning(f"[AUTO] No se pudo clasificar: {payload[:50]} del topic {topic}")

    def _process_temperature(self, payload: str, device_id: str, group_id: str, location: str, lab_session: str):
        """Procesar datos de temperatura"""
        try:
            value = float(payload)
            
            if -40 <= value <= 85:
                point = (Point("temperature")
                    .tag("device_id", device_id)
                    .tag("group_id", group_id)
                    .tag("location", location)
                    .tag("lab_session", lab_session)
                    .field("value", value)
                    .field("unit", "celsius")
                    .time(datetime.now(timezone.utc)))
                
                self._write_point_safe(point)
                logging.info(f"[DATA] ✅ Temperatura: {value}C from {device_id}")
                self.stats.points_written += 1
            else:
                logging.warning(f"[WARN] Temperatura fuera de rango: {value}")
                
        except ValueError as e:
            logging.error(f"[ERROR] Temperatura no es numero: {payload}")

    def _process_humidity(self, payload: str, device_id: str, group_id: str, location: str, lab_session: str):
        """Procesar datos de humedad"""
        try:
            value = float(payload)
            
            if 0 <= value <= 100:
                point = (Point("humidity")
                    .tag("device_id", device_id)
                    .tag("group_id", group_id)
                    .tag("location", location)
                    .tag("lab_session", lab_session)
                    .field("value", value)
                    .field("unit", "percent")
                    .time(datetime.now(timezone.utc)))
                
                self._write_point_safe(point)
                logging.info(f"[DATA] ✅ Humedad: {value}% from {device_id}")
                self.stats.points_written += 1
            else:
                logging.warning(f"[WARN] Humedad fuera de rango: {value}")
                
        except ValueError as e:
            logging.error(f"[ERROR] Humedad no es numero: {payload}")

    def _process_sound_level(self, payload: str, device_id: str, group_id: str, location: str, lab_session: str):
        """Procesar datos de nivel de sonido (dB)"""
        try:
            value = float(payload)
            
            if 0 <= value <= 120:
                point = (Point("sound_level")
                    .tag("device_id", device_id)
                    .tag("group_id", group_id)
                    .tag("location", location)
                    .tag("lab_session", lab_session)
                    .field("value", value)
                    .field("unit", "decibels")
                    .time(datetime.now(timezone.utc)))
                
                self._write_point_safe(point)
                logging.info(f"[DATA] ✅ Nivel Sonido: {value}dB from {device_id}")
                self.stats.points_written += 1
            else:
                logging.warning(f"[WARN] dB fuera de rango: {value}")
                
        except ValueError as e:
            logging.error(f"[ERROR] dB no es numero: {payload}")

    def _process_mpu_data(self, payload: str, device_id: str, group_id: str, location: str, lab_session: str):
        """Procesar datos del MPU6050"""
        try:
            data = json.loads(payload)
            timestamp = datetime.now(timezone.utc)
            points_written = 0
            
            # Acelerómetro
            if 'accel' in data:
                accel = data['accel']
                point = (Point("mpu_accelerometer")
                    .tag("device_id", device_id)
                    .tag("group_id", group_id)
                    .tag("location", location)
                    .tag("lab_session", lab_session)
                    .field("accel_x", float(accel.get('x', 0)))
                    .field("accel_y", float(accel.get('y', 0)))
                    .field("accel_z", float(accel.get('z', 0)))
                    .time(timestamp))
                self._write_point_safe(point)
                points_written += 1
                logging.info(f"[MPU] ✅ Acelerometro: x={accel.get('x',0):.2f}, y={accel.get('y',0):.2f}, z={accel.get('z',0):.2f}")
            
            # Giroscopio
            if 'gyro' in data:
                gyro = data['gyro']
                point = (Point("mpu_gyroscope")
                    .tag("device_id", device_id)
                    .tag("group_id", group_id)
                    .tag("location", location)
                    .tag("lab_session", lab_session)
                    .field("gyro_x", float(gyro.get('x', 0)))
                    .field("gyro_y", float(gyro.get('y', 0)))
                    .field("gyro_z", float(gyro.get('z', 0)))
                    .time(timestamp))
                self._write_point_safe(point)
                points_written += 1
                logging.info(f"[MPU] ✅ Giroscopio: x={gyro.get('x',0):.2f}, y={gyro.get('y',0):.2f}, z={gyro.get('z',0):.2f}")
            
            # Temperatura MPU
            if 'temp' in data:
                point = (Point("mpu_temperature")
                    .tag("device_id", device_id)
                    .tag("group_id", group_id)
                    .tag("location", location)
                    .tag("lab_session", lab_session)
                    .field("value", float(data['temp']))
                    .field("unit", "celsius")
                    .time(timestamp))
                self._write_point_safe(point)
                points_written += 1
                logging.info(f"[MPU] ✅ Temp Interna: {data['temp']:.2f}C")
            
            self.stats.points_written += points_written
            
        except json.JSONDecodeError as e:
            logging.error(f"[ERROR] MPU JSON invalido: {e}")
        except Exception as e:
            logging.error(f"[ERROR] Procesando MPU: {e}")

    def _process_json_data(self, payload: str, device_id: str, group_id: str, sensor_type: str, location: str, lab_session: str):
        """Procesar datos JSON genéricos"""
        try:
            data = json.loads(payload)
            timestamp = datetime.now(timezone.utc)
            points_written = 0
            
            for key, value in data.items():
                if isinstance(value, (int, float)):
                    point = (Point("sensor_data")
                        .tag("device_id", device_id)
                        .tag("group_id", group_id)
                        .tag("location", location)
                        .tag("lab_session", lab_session)
                        .tag("sensor_type", sensor_type)
                        .tag("field", key)
                        .field("value", float(value))
                        .time(timestamp))
                    self._write_point_safe(point)
                    points_written += 1
                    
            logging.info(f"[JSON] ✅ Procesados {points_written} campos de {device_id}")
            self.stats.points_written += points_written
            
        except json.JSONDecodeError as e:
            logging.error(f"[ERROR] JSON invalido: {e}")

    def _write_point_safe(self, point: Point):
        """Escribir punto a InfluxDB"""
        try:
            self.write_api.write(bucket=self.influx_bucket, record=point)
        except Exception as e:
            self.stats.errors += 1
            logging.error(f"[ERROR] Escribiendo a InfluxDB: {e}")

    def print_stats(self):
        """Mostrar estadísticas"""
        uptime = datetime.now() - self.stats.start_time
        rate = self.stats.points_written / max(uptime.total_seconds(), 1)
        
        print(f"\n{'='*60}")
        print(f"ESTADISTICAS IoT BRIDGE")
        print(f"{'='*60}")
        print(f"Tiempo activo:           {uptime}")
        print(f"Mensajes recibidos:      {self.stats.messages_received}")
        print(f"Puntos escritos:         {self.stats.points_written}")
        print(f"Errores:                 {self.stats.errors}")
        print(f"Tasa escritura:          {rate:.2f} puntos/seg")
        print(f"Topics descubiertos:      {len(self.stats.discovered_topics)}")
        
        if self.stats.discovered_topics:
            print(f"\nTopics encontrados:")
            for topic in sorted(self.stats.discovered_topics):
                print(f"  - {topic}")
        
        print(f"{'='*60}\n")

    def _setup_signal_handlers(self):
        """Configurar señales"""
        def signal_handler(signum, frame):
            logging.info(f"Senal {signum} recibida. Cerrando...")
            self.running = False
        
        signal.signal(signal.SIGINT, signal_handler)
        signal.signal(signal.SIGTERM, signal_handler)

    def run(self):
        """Ejecutar el bridge"""
        self._setup_signal_handlers()
        
        try:
            logging.info(f"Conectando a {self.mqtt_broker}:{self.mqtt_port}")
            self.mqtt_client.connect(self.mqtt_broker, self.mqtt_port, 60)
            
            logging.info("Bridge iniciado - Modo descubrimiento activo")
            print("\n" + "="*60)
            print("MODO DESCUBRIMIENTO ACTIVADO")
            print("El bridge esta escuchando TODOS los topics usc/iot/#")
            print("Se mostraran todos los topics y payloads que lleguen")
            print("Presiona Ctrl+C para detener y ver el resumen")
            print("="*60 + "\n")
            
            last_stats_time = datetime.now()
            stats_interval = 30  # Estadísticas cada 30 segundos para ver descubrimiento rápido
            
            while self.running:
                self.mqtt_client.loop(timeout=1.0)
                
                now = datetime.now()
                if (now - last_stats_time).total_seconds() >= stats_interval:
                    self.print_stats()
                    last_stats_time = now
                    
                time.sleep(0.01)
                
        except KeyboardInterrupt:
            logging.info("Interrupcion por teclado")
        except Exception as e:
            logging.error(f"Error critico: {e}")
        finally:
            self._cleanup()
    
    def _cleanup(self):
        """Limpiar recursos"""
        logging.info("Limpiando recursos...")
        
        try:
            if hasattr(self, 'mqtt_client'):
                self.mqtt_client.disconnect()
        except:
            pass
            
        try:
            if hasattr(self, 'influx_client'):
                self.influx_client.close()
        except:
            pass
            
        self.print_stats()
        
        # Guardar topics descubiertos en un archivo
        if self.stats.discovered_topics:
            topics_file = Path(__file__).parent / 'discovered_topics.txt'
            with open(topics_file, 'w') as f:
                f.write("Topics descubiertos:\n")
                f.write("=" * 50 + "\n")
                for topic in sorted(self.stats.discovered_topics):
                    f.write(f"{topic}\n")
            logging.info(f"Topics guardados en: {topics_file}")
        
        logging.info("Bridge cerrado")


def main():
    """Función principal"""
    print("""
    ==================================================
    IoT Bridge: MQTT -> InfluxDB (MODO DESCUBRIMIENTO)
    ==================================================
    """)
    
    try:
        env_file = find_env_file()
        
        if not env_file:
            print("\n[ERROR] No se encontro archivo .env")
            sys.exit(1)
        
        # Verificar token
        load_dotenv(env_file)
        if not os.getenv('INFLUXDB_TOKEN'):
            print("\n[ERROR] INFLUXDB_TOKEN no esta configurado")
            sys.exit(1)
        
        bridge = IoTBridge(env_file)
        bridge.run()
        
    except Exception as e:
        logging.error(f"Error: {e}")
        sys.exit(1)


if __name__ == "__main__":
    main()