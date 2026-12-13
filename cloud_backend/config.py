import os
from dotenv import load_dotenv

load_dotenv()


def _f(name, default):
    return float(os.getenv(name, default))


DATABASE_URL = os.environ["DATABASE_URL"]
DB_SSL = os.getenv("DB_SSL", "true").lower() == "true"
DB_WRITE_INTERVAL_S = _f("DB_WRITE_INTERVAL_S", "1.0")

MQTT_HOST = os.environ["MQTT_HOST"]
MQTT_PORT = int(os.getenv("MQTT_PORT", "8883"))
MQTT_USER = os.getenv("MQTT_USER") or None
MQTT_PASSWORD = os.getenv("MQTT_PASSWORD") or None
MQTT_TLS_INSECURE = os.getenv("MQTT_TLS_INSECURE", "true").lower() == "true"
TOPIC_PREFIX = os.getenv("TOPIC_PREFIX", "fardriver")

TRIP_ACTIVE_CUR_A = _f("TRIP_ACTIVE_CUR_A", "2.0")
TRIP_IDLE_TIMEOUT_S = _f("TRIP_IDLE_TIMEOUT_S", "120")
CELL_DELTA_WARN_MV = _f("CELL_DELTA_WARN_MV", "50")
CELL_DELTA_CRIT_MV = _f("CELL_DELTA_CRIT_MV", "100")

CORS_ORIGINS = [o.strip() for o in os.getenv("CORS_ORIGINS", "*").split(",") if o.strip()]
