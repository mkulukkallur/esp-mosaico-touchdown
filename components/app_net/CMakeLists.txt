idf_component_register(SRCS "app_net.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES esp_wifi esp_netif esp_event esp_http_client esp-tls esp_timer mbedtls log)
