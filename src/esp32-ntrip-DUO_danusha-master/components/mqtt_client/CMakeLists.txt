idf_component_register(SRCS "mqtt_client.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp-mqtt nvs_flash esp_netif)
